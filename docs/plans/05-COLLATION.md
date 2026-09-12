# Plan: collation, and everything shaped like it

Carrying a property the library cannot portably invent, without either
guessing a value or destroying one.

## Why

Two facts, both established against live servers.

**The first: a value Schemata does not carry is a value it silently
destroys.** On MySQL 8.4.8, a column collated by hand:

```
after hand-collation                     utf8mb4_bin
after a MODIFY that did not mention it   utf8mb4_0900_ai_ci
```

`ALTER TABLE ... MODIFY COLUMN` resets the collation to the table default
whenever the statement does not name one. So a `token_hash` deliberately set
to `utf8mb4_bin` becomes case-insensitive because somebody lengthened a
neighbouring column, and nothing says so. The SQLite rebuild is worse: it
regenerates `CREATE TABLE` from the model, so anything the model does not know
about is simply gone.

Today Schemata emits both of those statements. This is a live defect, not a
missing feature, and the fix does not depend on any of the design below.

**The second: a portable vocabulary for collation would be a lie.** The
114-table schema in `examples/hbw` uses four:

| collation | columns |
|---|---|
| `utf8mb4_0900_ai_ci` | 151 |
| `utf8mb4_unicode_ci` | 106 |
| `utf8mb4_uca1400_ai_ci` | 16 |
| `utf8mb4_bin` | 6 |

Three of those four are case-insensitive and sort differently from each other.
An enum of `case_sensitive` / `case_insensitive` collapses them into one, and
the next `ensure_schema` proposes rewriting 122 columns to "fix" a database
that was already right -- the same phantom drift that folding every integer
into `int64` would have caused, arriving by a different route.

Nor can the mapping be inferred. MariaDB has no `utf8mb4_0900_ai_ci` at all.
And `NOCASE` is not `ai_ci`: SQLite's `NOCASE` folds the 26 ASCII letters and
nothing else, so `Arger` and `arger` match under it and `Ärger` and `ärger`
do not.

## The governing rule

> The equivalence between two engines' collations is a claim about the data,
> not about the engines.

`NOCASE` behaves like `utf8mb4_0900_ai_ci` for ASCII-only names and does not
for anything else. Only whoever owns the data can say which case they are in,
so the library must **carry the value faithfully and never invent it**.

That gives three obligations, and they are the whole design:

1. **Never guess.** Schemata ships no built-in mappings between engines'
   collations. `DESIGN.md` documents one as a starting point; it is text in a
   document, not a default in the code.
2. **Never destroy.** A column the model says nothing about keeps whatever the
   database gave it, across a `MODIFY` and across a rebuild.
3. **Never go quiet.** A model that names a collation for one engine and not
   another is refused by `validate()` -- one message per alias, naming a
   column that wants it and the line that would answer it -- rather than
   falling back to the engine's default.

## The format

Aliases, declared once per model, referenced by name per column. Three lines
of declaration cover a hundred columns; the alternative -- a dialect-tagged
literal at each use -- is correct and unusable.

```cpp
m.collation("ci",  Dialect::mysql,   "utf8mb4_0900_ai_ci")
 .collation("ci",  Dialect::mariadb, "utf8mb4_uca1400_ai_ci")
 .collation("ci",  Dialect::sqlite,  "NOCASE")

 .collation("bin", Dialect::mysql,   "utf8mb4_bin")
 .collation("bin", Dialect::mariadb, "utf8mb4_bin")
 .collation("bin", Dialect::sqlite,  "BINARY");

// and then, in describe():
e.prop("account_name", &A::account_name).max_length(64).collation("ci");
e.prop("token_hash",   &A::token_hash).max_length(64).fixed_length().collation("bin");
```

An alias is a name the implementer chose, and the mapping beside it is the
claim they are making. Schemata's job is to hold them to it consistently, and
to notice when one is missing.

## Phases

| # | phase | status |
|---|---|---|
| C1 | Carry a collation through the model | done |
| C2 | Emit it | done |
| C3 | Read it back | done |
| C4 | Compare it | done |
| C5 | Preserve what the model does not speak for | done |
| C6 | Scaffold it | done |
| C7 | Write the rule down | done |

Verified against SQLite, MySQL 8.4.8 and MariaDB 12.3: 724 tests pass, of
which 18 are collation tests run identically against all three and 9 are
SQLite DDL-scanner tests added after review.

## Phase C1 -- carry a collation through the model

`Column::collation` holds an alias name, or nothing. `Collations` holds the
alias table -- `(alias, dialect) -> the engine's own name` -- and lives on the
`Model`, because it is a property of the schema rather than of one entity.

A collation name reaches DDL as syntax rather than as a bound parameter, so it
is the same injection surface as an identifier (D8) and gets the same
treatment: `Collations::add` refuses anything outside `[A-Za-z0-9_]` on the
spot, and the emitter refuses again before writing it.

`validate(dialect)` gains two rules: an alias with no mapping for that dialect
is an error, reported once per alias rather than once per column that wears
it; and a collation on a column that is not text is an error, because on every
engine here it would either be ignored or refused.

Also in this phase, a pre-existing gap in `fingerprint()`: it covers name,
type, nullability, keys and length, and not `precision`, `scale`, `allowed`,
`fixed_length` or `on_update_now`. A model whose only change is
`.precision(3)` to `.precision(6)` therefore hashes the same, and
`ensure_schema` skips the read that would have healed it. Collation would
land in the same hole, so all of them go in together.

## Phase C2 -- emit it

`COLLATE <name>` after the type in a column definition, on all three engines,
which spell this one the same way.

The four emitters that render a column definition take the engine's name as a
parameter rather than the alias: aliases are a model concept and resolving
them needs the model, so the DDL layer deals only in what the engine calls
things. It stays a pure string function of its arguments.

## Phase C3 -- read it back

`SnapshotColumn::collation`, the literal the engine reported.

MySQL family: `COLLATION_NAME` from `information_schema.COLUMNS`, which is
NULL for anything that is not a string.

SQLite: nowhere but the stored `CREATE TABLE` text, as with `CHECK`
constraints -- `pragma_table_info` has no column for it. One column's
definition is the text between two depth-zero commas, which needs a scanner
that understands quoting and nesting; matching `COLLATE` in the whole table's
DDL would attribute one column's collation to another, and that is phantom
drift with a rebuild behind it.

## Phase C4 -- compare it

`comparable_collation(name, dialect)`, beside `comparable_type` and
`comparable_action` and for the same reason. Both sides pass through it:

- Names are case-insensitive on all three engines, so the comparison folds
  case while emission stays verbatim.
- On SQLite, a column with no `COLLATE` clause is `BINARY`, so absent and
  `BINARY` are the same thing and must compare equal or every such column
  drifts forever.

A column whose model says nothing about collation is not compared at all.
That is what keeps every existing model -- which is all of them -- from
drifting the moment this ships.

A change of collation is `destructive`: it changes what equality and ordering
mean, so a unique index over the column can start rejecting rows it accepted,
and any index on it is rebuilt.

## Phase C5 -- preserve what the model does not speak for

The fix for the defect at the top. When an operation rewrites a column the
model has no collation for, the collation the database reported is carried
into the statement, so a `MODIFY` emitted for an unrelated reason no longer
resets it and a rebuild no longer drops it.

Precedent: the rebuild already carries triggers across verbatim for exactly
this reason -- Schemata does not model them, so it puts them back as it found
them rather than destroying them.

Verified per engine by a test that sets a collation by hand, provokes an
unrelated change, and reads the collation back.

## Phase C6 -- scaffold it

A scaffolded model declares the collations its source database actually used,
aliased by the engine's own name for them, with the other two dialects left
blank and commented.

Blank rather than guessed, and `validate()` refuses a blank -- so scaffolding
from MariaDB and applying to SQLite stops and says there are three collations
nobody has decided about yet, instead of quietly giving them all the default.
The gap is the point: it is the one part of the model that cannot be derived
from the source database, and it is put where it cannot be missed.

## Phase C7 -- write the rule down

A decision in `DESIGN.md`, stated generally rather than about collation,
because collation is only the first property with this shape. Character set,
storage engine and row format are all meaningful, engine-specific, and
destroyed by regeneration.

> Carry it faithfully, never invent it, make an unmapped dialect loud.

Written up as D12 in `DESIGN.md`, stated over properties in general rather
than over collation.

## What the exercise found

**The defect was real and is fixed.** `MODIFY COLUMN` resetting a collation
it did not name was reproduced on MySQL 8.4.8 and on MariaDB, and the SQLite
rebuild losing one was reproduced too. All three now carry the database's own
value forward when the model has nothing to say, and a live test per engine
sets a collation by hand, provokes an unrelated change, and reads it back.

**A second defect turned up beside it.** `fingerprint()` covered a column's
name, type, nullability, keys and length and nothing else -- not `precision`,
`scale`, `allowed`, `fixed_length` or `on_update_now`, all added during the
type work and none of them hashed. A model whose only change was
`.precision(3)` to `.precision(6)` therefore hashed identically to the one
before it, and `ensure_schema` took the fast path straight past the drift it
was asked to heal. The same hole would have swallowed collation. Fixed with
the rest, and now covered by a test that varies one property at a time.

**The real schema decided the scaffolder's rule.** Of 279 text columns across
114 tables, seven ask for a collation other than their table's default:

| column | collation | table's default |
|---|---|---|
| `accounts.account_json` | `utf8mb4_bin` | `utf8mb4_0900_ai_ci` |
| `account_mail.mail_json` | `utf8mb4_bin` | `utf8mb4_0900_ai_ci` |
| `characters.state_json` | `utf8mb4_bin` | `utf8mb4_0900_ai_ci` |
| `character_items.item_json` | `utf8mb4_bin` | `utf8mb4_0900_ai_ci` |
| `character_pets.pet_json` | `utf8mb4_bin` | `utf8mb4_0900_ai_ci` |
| `admin_audit.detail` | `utf8mb4_bin` | `utf8mb4_unicode_ci` |
| `player_coins.account_name` | `utf8mb4_0900_ai_ci` | `utf8mb4_uca1400_ai_ci` |

Six JSON documents and an audit line pinned so that nothing about them is
folded, and one primary key pinned so that it matches the table it is looked
up against. Every one of them is a value an unrelated `ALTER` would have
destroyed yesterday, and none of the other 272 columns is making any claim at
all -- which is why the scaffolder writes down deviations and stays quiet
about inheritance. Writing all 279 down would have been faithful and useless.

**The refusal stayed proportionate.** `validate()` reports one message per
alias rather than per column, naming a column that wants it and the line that
would answer it. Per column, a scaffolded model would have produced hundreds
of copies of the same sentence.

## What review found

A review pass over the finished work turned up six defects, four of them in
the SQLite DDL scanner and every one of them in exactly the case the scanner
exists for: DDL that Schemata did not write.

- **Comments are part of the stored text.** SQLite keeps the `CREATE TABLE`
  string verbatim, comments included. The mask did not know about them, so an
  apostrophe in one opened a string that ran to the next quote anywhere in the
  table, a comma in one split a clause that was not there and shifted every
  column after it, and the word COLLATE in one was read as syntax. All three
  attribute one column's clause to another.
- **COLLATE is also an operator.** It appears inside `CHECK` constraints and
  generated-column expressions, saying nothing about how the column itself
  compares. The scanner matched at any nesting depth, so
  `CHECK (a COLLATE NOCASE <> '')` invented a collation the column never had
  -- and the rebuild would then have written it into the table for real.
- **A quoted collation name was dropped.** `COLLATE "NOCASE"` read as nothing,
  which every tool that quotes identifiers by habit produces, and a rebuild
  would then lose it.
- **A doubled quote in a column name lost the clause.** `"we""ird"` was read
  as `we`, which matches nothing `pragma_table_info` reports.
- **The carry-forward ignored the column's new type.** A model that retyped a
  column from text to an integer still carried the old collation into the
  statement, emitting `BIGINT COLLATE utf8mb4_bin` -- and for a blob, something
  MySQL rejects outright, since a BLOB's charset is `binary`. `validate()`
  already refused a *declared* collation on such a column; the path that does
  not go through the model bypassed the rule.
- **The scaffolder could emit a model its own `validate()` refuses.** SQLite
  accepts `n INT COLLATE NOCASE`, so a foreign schema can hand back a collation
  on a column that is not text.

All six are fixed, each with a test naming the input that provoked it.

Two further findings were left open deliberately and written down instead:

- The collation parameter on the DDL emitters keeps its default. Requiring it
  would touch forty-odd call sites that render a column for their own sake and
  have nothing to do with collation; the obligation is stated at the
  declaration instead, where someone adding a call will read it.
- An **index's** own collation is not carried at all, and a rebuild drops it.
  SQLite reports nothing about it through any pragma. That is the same failure
  one level up from the column, it is pre-existing, and it is now recorded as a
  known divergence in `DESIGN.md` rather than left implied.
