# Plan: sch_mariadb

MariaDB backend. Links MariaDB Connector/C supplied by the implementer.

Built from the same source as `sch_mysql`. This plan covers only what
genuinely diverges; everything in the MySQL plan applies unless contradicted
here.

## Status

| Phase | Item | State |
|---|---|---|
| 1 | Connect and dialect detection | done, shared |
| 2 | Prepared statements | done, shared |
| 3 | Transactions | done, shared |
| 4 | Schema reader divergences | done |
| 5 | Type mapping divergences | done |
| 6 | Feature gating by version | done, smaller than planned |

## Why a separate archive at all

The client libraries are interchangeable at the API level, so one driver
source serves both. They are not interchangeable at the *link* level -- a
project has one or the other installed, rarely both -- and the DDL the two
servers accept differs enough that the differ must know which it is talking
to.

Hence: one source, two archives, and a runtime dialect check that does not
trust the link-time choice.

## Version numbering is not comparable across flavours

MariaDB 10.x, 11.x and 12.x are all *newer* than MySQL 8.x. Any feature gate
that compares a raw version number without first branching on the flavour
will be wrong, usually in the direction of assuming a feature exists.

Gate on `Dialect` first, version second. Always.

## Phase 4 -- schema reader divergences

### JSON is not a type

This is the trap that will cost the most time, so it goes first.

MySQL has a native `JSON` column type. MariaDB does not: `JSON` is an alias
for `LONGTEXT` carrying an automatic `CHECK (json_valid(col))` constraint.

Consequences:

- `information_schema.COLUMNS` reports `longtext` on MariaDB and `json` on
  MySQL for the same declaration.
- `information_schema.CHECK_CONSTRAINTS` gains a constraint on MariaDB that
  the model never declared. A differ that does not know this will try to drop
  it on every single run, forever.

The reader must recognise the `json_valid` check and fold it back into "this
column is JSON", rather than surfacing it as a constraint.

### CHECK_CONSTRAINTS has a different shape

Both servers expose the table, with different columns and different
population rules. Read them through separate queries rather than one shared
query with optional columns.

MariaDB also reports the auto-generated JSON checks here; MySQL does not have
them to report.

### Types that exist only on MariaDB

`UUID` (10.7+), `INET4` (10.10+), `INET6` (10.5+). The scaffolder must map
them to something sensible on the way out; the differ must never emit them
for a MySQL target.

### Sequences

MariaDB has `CREATE SEQUENCE`; MySQL does not. Not needed for the initial
model -- identity columns cover it -- but the schema reader must not choke on
a sequence that already exists in a database it is scaffolding, and must not
mistake one for a table.

## Phase 5 -- type mapping divergences

| Concern | MySQL | MariaDB |
|---|---|---|
| JSON | native `JSON` type | `LONGTEXT` + `json_valid` check |
| UUID | no native type | `UUID` (10.7+) |
| CHECK constraints | 8.0.16+ | 10.2+ |
| `RETURNING` | not supported | `INSERT`/`DELETE ... RETURNING` (10.5+) |
| Default charset | `utf8mb4` since 8.0 | varies by version; set explicitly |

`RETURNING` is worth using where available: it turns insert-then-fetch-id
into one round trip. Gate it on dialect and version, and keep the
`last_insert_id` path for MySQL.

Set the charset explicitly on connect regardless of server default. Already
done in phase 1.

## Phase 6 -- feature gating

`ServerVersion` and `parse_server_version` are done and public: the numbers
come first in what both families report, and everything after them is
ignored. `Connection::server_version()` handed back a string nothing could
compare, and string comparison gets `10.11.6` against `8.4.0` backwards.

**The table is not.** It was to gate five features, and today Schemata emits
none of them:

- `check_constraints`, `native_json` -- Schemata's type vocabulary has no
  CHECK and no JSON, so there is nothing to gate.
- `returning_clause` -- MariaDB only, and `last_insert_id` already reads the
  generated key from the same round trip, so it would buy a second code path
  and nothing else.
- `drop_constraint_if_exists` -- MariaDB only. Emitting DDL one engine
  understands and the other does not, for the same model, is the divergence
  this library exists to remove.
- `instant_ddl` -- `ALGORITHM=INSTANT` is a real win on a large table, but it
  fails outright for changes it cannot do instantly, so it needs a retry path
  before it is safe to ask for.

That leaves one thing Schemata actually emits that an older server cannot
store: a default on a `TEXT` column, which needs MySQL 8.0.13 or MariaDB
10.2.1. It is checked in `ensure_schema` against the connected server, where
it names the model rather than letting the CREATE fail with a message about
the column. One rule is written out rather than tabulated; the comment on it
says where the table goes when there is a second.

Tests: the parser against the real strings both flavours report, including
the ones that embed the name (`10.11.6-MariaDB`, `12.3.1-MariaDB-log`) and a
distribution suffix, plus the ordering that string comparison gets wrong.

## Test environment

Local instance: `localhost:3307`.

**This instance holds real data.** The suite must be incapable of touching
it:

1. Create a scratch database per run:
   `schemata_test_<timestamp>_<pid>`.
2. `USE` it immediately; never issue an unqualified statement before that.
3. Drop **only** that database in teardown, and only if its name matches the
   `schemata_test_` prefix.
4. Never `DROP DATABASE` from a name that came from configuration, and never
   enumerate and clean databases by pattern -- the teardown drops the exact
   name it created, or it drops nothing.
5. Teardown runs on failure paths too, but a failed teardown must not mask the
   original test failure.

The same discipline applies to the MySQL instance even though it is empty
today. An empty server now is not a promise about later.

Credentials come from the environment, never from source or presets:

    SCHEMATA_TEST_MARIADB_HOST      default localhost
    SCHEMATA_TEST_MARIADB_PORT      default 3307
    SCHEMATA_TEST_MARIADB_USER
    SCHEMATA_TEST_MARIADB_PASSWORD

Tests needing a server skip cleanly when those are unset.
