# hbw -- a real schema, scaffolded

114 tables and 1147 columns across six databases, scaffolded from a live
MariaDB server with `schemata scaffold` and committed unedited.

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

Five of the six do exactly that. `logistics` is refused before any DDL runs,
because the source schema names an index `idx_ts` on four different tables --
ordinary where index names are per-table, impossible where they are
per-database. That refusal is the library working: the alternative is finding
out from SQLite, halfway through.

The same six were applied once to a live MySQL 8.4.8 during development, where
five report no drift and `characters` is refused for one column:
`character_prefs.ui_layout` is `TEXT NOT NULL DEFAULT ''` on MariaDB, and
MySQL cannot give a TEXT column a default at any version.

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

Nothing here is hand-edited, so a regeneration should produce the same files.
That is the other thing this directory checks: if a change to the emitter makes
these files different, the diff says exactly how. When collation support
landed, a regeneration changed four of the 121 generated files and left the
rest byte-identical.

The one thing that is *not* generated is the collation claim in `main.cpp`,
and that is the point: re-scaffolding overwrites everything it produced, and a
claim about what this data means on another engine is not something a tool
read out of a database.
