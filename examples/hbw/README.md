# hbw -- a real schema, scaffolded

114 tables and 1147 columns across six databases, scaffolded from a live
MariaDB server with `schemata scaffold`. Two lines of the output were changed
afterwards, both because the source schema says something one of the other two
engines cannot; see [Portability](#portability) below.

It is here as evidence rather than as a tutorial. A library can claim a type
vocabulary is sufficient; what settles it is a schema nobody designed to be
convenient. This one was not: it is an ordinary application schema, written by
hand over time, and it uses `bigint unsigned` for its keys, `enum` for its
status columns, `decimal` for its percentages, `char(64)` for its hashes,
`longtext` for its blobs of JSON, `datetime(3)` where milliseconds are enough
and `datetime(6)` where they are not.

## What it proves

`hbw_check` compiles every one of those `describe()` bodies and builds the six
models, so the claim is checked by the compiler on every build rather than
asserted in a document. It then validates each model against all three
dialects, which is where a column that cannot be expressed on one engine
shows up.

`hbw_check --apply <file>` goes further: it builds all six schemas in a SQLite
database and then asks `verify_schema` whether anything drifted. An empty
answer means the round trip closed -- the DDL Schemata emitted reads back as
the model that emitted it. SQLite because backends are chosen at link time and
that is the one needing no server, no credentials and no network.

All six do exactly that: 228 statements, no drift.

They were also applied to a live MySQL 8.4.8 and a live MariaDB 12.3.3, into a
scratch database dropped afterwards. All six round-trip on both, which is the
stronger claim -- the six schemas go into *one* database there, so a name that
collides across schemas would have shown up as well.

## Portability

Getting to that point took two edits, and what they were is more interesting
than the result. Both are cases where the source schema says something legal on
MariaDB and impossible somewhere else, and both were found by `validate()`
before a single statement ran -- which is the alternative to finding out from
the server, halfway through a migration.

**Six index names in `logistics` were qualified with their table.** The source
names an index `idx_ts` on seven different tables, and five more names on two
or three each -- 18 declarations sharing six names. Index names are per-table
on the MySQL family and per-database on SQLite, so `idx_ts` is ordinary in one
schema and impossible in the other. Each of the 18 is now `<table>_<name>`, the
form the diagnostic suggests.

This one has a price, and there is no version of it that does not: the names
have to differ on SQLite and are identical on MariaDB, so no single model can
match both. Applying this model back to the database it came from would propose
dropping 18 indexes and creating 18 others -- destructive, and refused unless
opted into. The rename is the right trade for a model that has to run
everywhere; it is the wrong one for a model that only ever runs where it was
read.

**`character_prefs.ui_layout` lost its default.** It is
`TEXT NOT NULL DEFAULT ''` on MariaDB, and MySQL cannot give a TEXT column a
default at any version -- not as a literal, and not in the parenthesised
expression form, which records the client connection's character set into the
default and so reads back differently depending on how the connection was made.

`validate()` offers two ways out: bound the column so it renders as
`VARCHAR(n)`, or drop the default. **Dropping the default is the one to take,
and the reason is worth knowing.** A declared length is compared by the differ;
a default deliberately is not, because engines rewrite defaults on the way in
and comparing them reports drift on a database that matches. So bounding the
column would trade a validate-time refusal on MySQL for a permanently refused
destructive diff on MariaDB -- unbounded to bounded can truncate -- while
dropping the default costs nothing the differ can see. What it does cost is an
`INSERT` written by hand outside Schemata, which must now name the column;
every insert Schemata generates names every column anyway.

Both edits are marked in the file they were made in, because those files carry
`Re-running the scaffold overwrites this file` at the top and mean it.

## Fidelity

1136 of the 1147 columns are expressed exactly. The 11 that are not are all
the same thing: a MySQL `TIMESTAMP` becomes a `DATETIME`.

That is a decision rather than a gap. `TIMESTAMP` converts to and from the
session's time zone on every read and write, so the same row read over two
connections configured differently gives two different instants, and the type
stops working in 2038. `DATETIME` stores what it is given. Schemata works in
UTC throughout, so the instants are identical wherever the session time zone
is UTC and correct rather than merely unchanged where it is not. See D7 in
`docs/DESIGN.md`.

The columns' defaults survive either way: `DEFAULT CURRENT_TIMESTAMP` and
`ON UPDATE CURRENT_TIMESTAMP` work on `DATETIME` too.

## Collations

Seven of the 1147 columns ask for a collation other than their table's
default: six JSON documents and an audit line pinned to `utf8mb4_bin` so that
case and accents are not folded away underneath them, and one primary key
pinned to `utf8mb4_0900_ai_ci` so that it matches the table it is looked up
against.

The scaffolded headers declare each of those for MariaDB, where they were
read, and leave the other two dialects commented out. That gap is deliberate:
whether SQLite's `NOCASE` means the same thing as `utf8mb4_0900_ai_ci`
depends on whether the column holds anything outside ASCII, which is a fact
about the data rather than about the engines. `main.cpp` is where the claim
gets made, with the reasoning written down beside it -- including the bit that
is only true while account names stay ASCII.

Take the claim away and `hbw_check` does not silently fall back to a default;
it refuses, naming the alias and the line that would answer it.

## Regenerating

```
SCHEMATA_PASSWORD=... schemata scaffold \
    --from mariadb://root@127.0.0.1:3307/hbw_commerce \
    --out examples/hbw/commerce \
    --namespace hbw::commerce \
    --context commerceSchema
```

A regeneration should produce the same files bar the two edits above. That is
the other thing this directory checks: if a change to the emitter makes these
files different, the diff says exactly how. When collation support landed, a
regeneration changed four of the 121 generated files and left the rest
byte-identical. When unique constraints started keeping their names, it
changed the six context headers -- each `.unique()` became a named unique
index -- and left every entity header byte-identical.

**Reapply the two portability edits afterwards.** Both are in files that say
`Re-running the scaffold overwrites this file` and both are marked at the top
of the file they are in:

- `logistics/logisticsSchema.h` -- qualify every index name shared by more than
  one table as `<table>_<name>` (six names, 18 declarations).
- `characters/charactersSchema.h` -- drop `.default_sql("''")` from
  `character_prefs.ui_layout`.

`hbw_check` catches it if you forget, which is the only reason a two-line
manual step is tolerable here at all.

The other thing that is *not* generated is the collation claim in `main.cpp`,
and that is the point: re-scaffolding overwrites everything it produced, and a
claim about what this data means on another engine is not something a tool
read out of a database.
