# Plan: sch_mysql

Oracle MySQL backend. Links `libmysqlclient` supplied by the implementer.

Shares `src/drivers/mysql/mysql_driver.cpp` with `sch_mariadb`: both client
libraries export the same `mysql_*` API, so the source is compiled twice and
only the linked library and a flavour define differ. Anything genuinely
divergent belongs in the MariaDB plan, not here.

## Status

| Phase | Item | State |
|---|---|---|
| 1 | Connect, charset, dialect detection | done |
| 2 | Prepared statements and `MYSQL_BIND` | done |
| 3 | Transactions | done |
| 4 | Schema reader | done |
| 5 | Type mapping | done |
| 6 | DDL emitter and non-transactional DDL | done |

## Phase 1 -- connect

Done. `mysql_init`, then `MYSQL_SET_CHARSET_NAME` **before**
`mysql_real_connect`, because the character set is negotiated during the
handshake and applying it afterwards leaves the first statements running
under the server default.

`utf8mb4`, never `utf8`. MySQL's `utf8` is a three-byte subset that cannot
represent anything outside the basic multilingual plane, so emoji and a good
deal of CJK silently fail to round-trip.

Dialect is detected from `mysql_get_server_info()`, not from the linked
library: MariaDB Connector/C talks to MySQL servers and vice versa, and the
DDL the two accept genuinely differs. Trusting the link-time choice would
emit the wrong migrations for a perfectly working connection.

## Phase 2 -- prepared statements

`mysql_stmt_init`, `mysql_stmt_prepare`, `mysql_stmt_bind_param`,
`mysql_stmt_execute`, `mysql_stmt_bind_result`, `mysql_stmt_fetch`,
`mysql_stmt_close`.

`MYSQL_BIND` is the awkward part and the reason this driver links vendor
headers rather than declaring the ABI itself.

Watch for:

- Every `MYSQL_BIND` must be zeroed before use. Uninitialised fields are read.
- `buffer_type` must match the column, and the buffer must outlive the call.
  Bind arrays therefore need storage that lives as long as the statement, not
  as long as the expression that built them.
- `length` and `is_null` are **pointers to** values the library writes, not
  values. They need stable storage too.
- Text and blob results need the two-pass dance: bind with a zero-length
  buffer, `mysql_stmt_fetch` returns `MYSQL_DATA_TRUNCATED`, read the real
  length from the bound `length` pointer, resize, then `mysql_stmt_fetch_column`.
  There is no way to know the length in advance.
- `mysql_stmt_store_result` buffers the whole result client-side. Without it
  the connection stays busy until the result is drained, and any other
  statement on that connection fails with "commands out of sync".

Tests: bind and read back every type in D7, nulls, empty strings, binary
blobs with embedded NULs, strings longer than one buffer, multi-row results,
re-executing a prepared statement with new parameters.

## Phase 3 -- transactions

`START TRANSACTION` / `COMMIT` / `ROLLBACK`, with `SAVEPOINT` for nesting.
Do not use `mysql_autocommit` to fake it; be explicit.

The RAII guard is the same shape as SQLite's, but see phase 6: DDL cannot
participate.

Tests: commit, rollback, rollback on scope exit, nesting, isolation level.

## Phase 4 -- schema reader

`information_schema`, filtered to the current database. Never read across
databases -- Schemata manages the user's tables in one schema, not the
server.

| Need | Source |
|---|---|
| Tables | `information_schema.TABLES` |
| Columns | `information_schema.COLUMNS` |
| Primary and unique keys | `information_schema.TABLE_CONSTRAINTS` + `KEY_COLUMN_USAGE` |
| Foreign keys | `KEY_COLUMN_USAGE` + `REFERENTIAL_CONSTRAINTS` for the actions |
| Indexes | `information_schema.STATISTICS` |
| Check constraints | `information_schema.CHECK_CONSTRAINTS` (8.0.16+) |

`REFERENTIAL_CONSTRAINTS` is what carries `ON DELETE` / `ON UPDATE`;
`KEY_COLUMN_USAGE` alone will not tell you the action, and a differ that
misses it will report no drift on a cascade that silently became a restrict.

`STATISTICS` reports one row per index *column*, ordered by `SEQ_IN_INDEX`.
Composite indexes must be reassembled in that order.

Index names are scoped per table in MySQL but per database in SQLite. The
snapshot needs to carry the table with the index name or the two engines
cannot share a comparison.

Tests: build a schema with every feature, read it back, assert the snapshot.

## Phase 5 -- type mapping

Per D7, plus the cases that bite:

- `bool` is `TINYINT(1)`. `information_schema` reports `COLUMN_TYPE` of
  `tinyint(1)`, which is how it is distinguished from a genuine small
  integer. The differ must not treat these as interchangeable.
- `DATETIME(6)` for `schemata::timestamp`. Without the `(6)` the fractional
  seconds are silently truncated, and a round-trip test will pass by accident
  at second granularity.
- `TIMESTAMP` is not `DATETIME`: it is stored as UTC and converted to the
  session time zone on read, which makes it time-zone dependent in a way that
  breaks reproducibility. Use `DATETIME` and handle UTC ourselves.
- `VARCHAR(n)` needs a length; `TEXT` cannot have a default value before
  8.0.13. Long strings without a declared max length therefore map to `TEXT`
  and lose defaults.
- Index key length is capped (3072 bytes on InnoDB with DYNAMIC row format).
  A `UNIQUE` on a long `VARCHAR` under utf8mb4 can exceed it -- 768 characters
  is the ceiling. Detect and report this at model-build time rather than
  letting migration fail.

Done. The index key length ceiling is checked in `Model::validate` rather
than left to fail at migration time, and it covers the primary key and the
index a `unique()` column implies as well as declared indexes -- because the
two servers fail differently and only one of them fails loudly. Verified
against both: MySQL refuses an unbounded column outright (1170) and an
over-long key outright (1071), while MariaDB 12.3 accepts the statement and
quietly indexes something else -- `USING HASH` for a unique index, a
768-byte prefix for the rest. Neither substitution shows up as drift
afterwards, since an index type and a prefix length are not part of the
snapshot, which is what makes catching it in the model worth doing.

Tests: the mapping table both directions, the `tinyint(1)` versus `tinyint`
distinction specifically, and the key limits in `test_validate.cpp`.

## Phase 6 -- DDL emitter and non-transactional DDL

**MySQL DDL causes an implicit commit.** A migration cannot be atomic. This
is the single most important constraint in this plan.

Consequences for the core Migrator (phase 8):

- Record progress **per statement**, not per migration.
- Every operation must be individually re-runnable, because a migration can
  and will die halfway.
- Never wrap DDL in a transaction and assume rollback works. It does not, and
  the failure is silent.

Prefer `IF NOT EXISTS` / `IF EXISTS` where MySQL supports it, which makes
re-running cheap rather than an error.

Quoting is backtick, doubled to escape -- already handled in `sch_core`.

Done, and phase 8 of the core plan records progress per statement exactly as
this asks. `CREATE TABLE IF NOT EXISTS` and `DROP TABLE IF EXISTS` are used
where they apply; the index and constraint forms are deliberately not, since
MariaDB has them and MySQL does not, and emitting different DDL per engine
for the same model is the divergence this library exists to remove.

Tests: every operation kind against a live server, and a deliberately failed
migration asserting that resumption completes it.

## Test environment

Local instance: `localhost:3306`, empty, usable for anything.

Even so, tests create a scratch database per run
(`schemata_test_<timestamp>_<pid>`), use it exclusively, and drop it in
teardown. An empty server today is not a promise about tomorrow, and the
suite must be safe to point at any instance.

Credentials come from the environment, never from source or presets:

    SCHEMATA_TEST_MYSQL_HOST      default localhost
    SCHEMATA_TEST_MYSQL_PORT      default 3306
    SCHEMATA_TEST_MYSQL_USER
    SCHEMATA_TEST_MYSQL_PASSWORD

Tests that need a server skip cleanly when those are unset, so the suite
stays green on a machine with no database.
