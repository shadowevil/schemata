# Schemata -- design record

Code-first relational mapping and schema management for C++20, targeting
SQLite, MySQL and MariaDB.

## What it is

Entity Framework Core's useful half, without the parts that do not survive
the trip to C++. The C++ code is the authoritative schema: it builds the
database, heals it, attests to it, and can be scaffolded back out of a
database that already exists.

## What it is not

Deliberately dropped, with reasons:

| Dropped | Why |
|---|---|
| LINQ provider | C++ has no expression trees. Emulating one costs sqlpp11-scale compile times for no gain over a fluent builder. |
| Lazy-loading proxies | No runtime codegen or virtual interception. Accidental N+1 is also the worst thing EF does to production systems; explicit loading is better, not merely cheaper. |
| Shadow properties, owned types, split queries, compiled queries | Solve problems Schemata does not have yet. |
| Streaming cursors | Everything materialises. Decided in Q1. |

## Settled decisions

### D1 -- Type-check at the surface, lower to a runtime AST

Operators on member pointers are type-checked at the API surface, then
immediately produce small runtime `Expr` nodes rather than nesting template
types. Templates stay one layer deep; everything below is ordinary
polymorphic code that compiles once. This is what keeps compile times flat
and error messages readable.

### D2 -- One `describe()` per entity

Member pointers give the type-safe handle for queries; running `describe()`
once at startup builds the runtime `Model` that migrations and the differ
consume. One source of truth, two consumers. Designed so C++26 static
reflection can make `describe()` optional later without changing anything
else.

### D3 -- Value navigations only

The foreign key is the truth. Navigations are plain value containers,
populated only by an explicit `include()`. No identity map, no handles, no
lazy loading, no deferred iterator. SQL is always predictable from reading
the call site.

A navigation is declared in `describe()` alongside the columns:

    e.has_many("posts", &User::posts, &Post::author_id);   // std::vector<Post>
    e.has_one("author", &Post::author, &Post::author_id);  // std::optional<User>

and nothing about it reaches the database. It is not a column, so it is
absent from the DDL, the model fingerprint, every INSERT and every SELECT --
which is why adding one can never cause drift. A reference navigation is
spelled `std::optional<T>` rather than a plain `T` on purpose: otherwise
"nobody loaded it" and "a related row full of defaults" would be the same
object.

**Loading a navigation.** `include()` runs a second statement rather than a
join:

    SELECT <parents> FROM users WHERE ...
    SELECT <children> FROM posts WHERE posts.author_id IN (?, ?, ?) ORDER BY posts.id

A join would repeat every parent once per child, leaving the materialiser to
collapse the duplicates and the caller to pay for the parent's wide columns
again on every row; two collection navigations would multiply against each
other. Two statements cost one extra round trip and stay two statements
whatever the fan-out, and both are plain enough to recognise in a slow query
log. The `IN` list is chunked at 500 keys, because every engine has a ceiling
on placeholders per statement and a list in the tens of thousands stops the
planner using the index it was meant to use.

Distinct keys only, nulls skipped -- an absent foreign key points at nothing,
and nothing compares equal to `NULL` anyway. Each navigation is cleared
before it is filled, so including twice replaces rather than appends. Related
rows come back ordered by the target's key, so a collection holds the same
rows in the same order on every engine.

The one thing this shape gives up is the single round trip. It is not a
cartesian product, a `DISTINCT`, or a window function away from being one:
the parent keys have to be known before the children can be asked for. Where
that round trip matters, write the join by hand.

**Filtering by a navigation.** `where_any()` and `where_none()` lower to a
correlated `EXISTS` rather than a join, for the same reason and one more:

    SELECT <parents> FROM users
    WHERE EXISTS (SELECT 1 FROM posts
                  WHERE posts.author_id = users.id AND (posts.view_count > ?))

A join here would not merely repeat the parent -- it would change the answer.
`take(10)` would bound child rows rather than parents, `count()` would report
matches rather than entities, and the materialiser would hand back the same
user once per qualifying post. `EXISTS` keeps the `FROM` clause one table, so
every one of those keeps meaning what it meant, and the planner gets a
semi-join it can stop at the first match of.

The inner predicate resolves against the *target* entity. That is not the
outer scope with an exception carved in it: inside the subquery a member of
the queried entity genuinely is not in scope, and admitting one would
correlate it to the outer row and quietly match every child. So it is
refused, and the one rule the outer resolver enforces -- "only columns of the
queried entity" -- is the rule that must not be reused there.

What this does not buy is reading a child's columns in the parent's result.
That is `include()`, in its second statement.

**Grouping is where the engines disagree.** The MySQL family runs with
`ONLY_FULL_GROUP_BY` and refuses a bare column that is neither grouped nor
aggregated; SQLite accepts it and answers from an arbitrary row of the group.
Passing that through would produce a query that works on a developer's SQLite
and returns different numbers in production -- the exact failure this library
exists to prevent. So the select list, the grouping and the ordering are
checked against each other before any SQL is emitted, on every engine
equally, and a query the two families would answer differently is refused on
both.

**An average is a double everywhere.** Left to itself the MySQL family
averages whole numbers as `DECIMAL`, rounded to the four places
`div_precision_increment` allows, so 1, 1 and 2 average to 1.3333 there and to
1.3333333333333333 on SQLite. `avg()` is emitted there as `AVG(column * 1E0)`,
which makes the argument DOUBLE and the result a double that agrees with
SQLite's to within its precision. Multiplied rather than cast, because
`CAST(... AS DOUBLE)` needs MySQL 8.0.17 and the supported floor is 8.0.

### D4 -- One differ, three front doors

    ensure_schema()   build and heal: apply the diff now
    verify_schema()   attest only: report drift, change nothing
    migrate()         apply ordered migrations, schema and data

`ensure_schema()` and `verify_schema()` consume the same differ,
`diff_schema(model, snapshot, dialect)`. `migrate()` does not: it
carries hand-written SQL, run once each in a recorded order, because a pure
differ can never distinguish a rename from a drop-plus-add and cannot see a
backfill at all. Generating migration steps from the model would mean
keeping a snapshot of the previous model to diff against -- a second source
of truth, and a worse one than the database itself. The two are meant to run
together: `migrate()` for the steps only a person could know about, then
`ensure_schema()` for everything derivable.

Some of those steps need the schema first -- a seed inserts into tables the
model makes -- and some have to happen before it: a column replaced by one
computed from a join has to be carried while the old column still exists,
and the differ would only drop it. So a migration has a phase. The startup is
`migrate()` for `before_schema`, `ensure_schema()`, `migrate()` for
`after_columns` -- a backfill of the columns the schema pass just added, before
the CHECKs and keys on them that it held back, which a second
`ensure_schema()` then adds -- and `migrate()` for `after_schema`, each given
the whole list, and a migration of phase `any` --
every migration written before phases, and the default -- runs in whichever
pass comes first. A `before_schema` migration exists to carry an old shape's
rows into the new one, and a database with no tables has neither, so there it
is recorded as run without running and `ensure_schema()` builds the new shape
directly. Deciding that from whether the database is empty when the
migration comes to run -- asked at the start, and again once an earlier
migration of the call has run statements -- is what keeps a new database and
an upgraded one arriving at the same schema by the only two routes they can
take: a list that builds the old shape itself has rows to carry by then. The order rule follows the
passes: a new migration may not sort before a recorded one of its own pass.

**Safety rail.** Destructive operations -- `DROP COLUMN`, `DROP TABLE`,
narrowing a type, moving the primary key -- are refused by default and
reported. `ensure_schema()` can only add and widen unless destruction is
explicitly opted into per run.

**Asking the rows.** Some changes are harmless or not depending only on the
rows already there: a new CHECK, a new foreign key, a collation move under a
unique index or a key. Classing them by the worst case refused them on every
database that holds data, where no run may be allowed `allow_destructive`, so
the differ attaches a question to such an operation instead -- a `RowProbe`,
one `SELECT` that counts the rows that break it and one that fetches the first
-- and the severity it has when every count is 0. `diff_schema()` reads no
rows and reports the operation at its worst; `ensure_schema()` and
`verify_schema()` ask the table before anything is sent, settling it to the
clean severity or keeping it destructive with the count and the first row in
its description, so `verify_schema()` reports what a run would do. The
questions are:

- a CHECK: `SELECT COUNT(*) FROM t WHERE NOT (<expr>)`. A row where the rule
  is unknown passes, as it does at the server. It is added after the run's
  columns have moved to their new collations, so every reference to a moving
  column is read `(<column> COLLATE <new>)`, as for a collation move below:
  asked as the column stood, `'A'` met `code IN ('a', 'b')` case-insensitively
  and the ADD failed once `code` was `utf8mb4_bin`, the MODIFY committed. A
  CHECK naming a column the same run adds cannot be put to the rows as they
  stand -- the servers refuse the name, and SQLite reads a double-quoted name
  it has no column for as a string and answers for another rule -- but every
  row takes one value in it, so each reference is read as that value: NULL
  for a nullable column with no default or a default of NULL, or a default
  that is a plain integer, TRUE or FALSE on a column holding numbers. The
  servers read such a number in the rule as they read the column; SQLite
  gives a bare number no affinity and an INTEGER column its own, so
  `(0) <> '0'` holds where `lvl <> '0'` does not, and there the value is read
  `CAST(<value> AS <the column's declared type>)`, which carries the column's
  affinity. Where the value is anything
  else -- an expression, a time, a string the column's collation or affinity
  would read otherwise -- the question is whether the table has rows at all:
  none, and it breaks nothing.
- a foreign key: the child rows whose key columns are all non-NULL and that
  match no parent row (MATCH SIMPLE). On MariaDB, `(<child columns>) NOT IN
  (SELECT <parent columns> FROM p WHERE <each> IS NOT NULL)`, which the server
  materializes once and looks each child row up in. A correlated `NOT EXISTS`
  there scanned the parent per child row, and its subquery cache keyed each
  answer on the child's value under the collation the column has now, not the
  one the question compares under: `'q1'` took the answer cached for `'Q1'`,
  an orphan went uncounted, and the key's re-add failed with the key dropped.
  On MySQL, and SQLite, the `NOT EXISTS`, which MySQL runs as an anti-join
  over the parent's rows materialized once, where it plans a `NOT IN` over
  more than one column as a scan of the parent per child row. A pair the run
  moves either end of to another collation is compared under the collation
  it moves to, for a key the run adds as for one it lifts. A key on a column
  the same run adds nullable, without a default, is not asked about: it holds
  NULL in every row. A key on one the run adds otherwise cannot be put to the
  rows, which do not have the column yet, so the question is whether the table
  has any, as for such a CHECK. A key into a table the same run creates finds
  no parent, so every row with a value in the key breaks it.
- a collation move: for each primary key and unique index over the column, the
  rows in groups of more than one under `GROUP BY <columns> COLLATE <new>`,
  NULLs left out; for each key lifted around it, the orphan question with both
  sides under the new collation; for each CHECK over it, the CHECK question
  with every reference to a moving column read `(<column> COLLATE <new>)`.
  MySQL refuses a MODIFY a row's CHECK then fails (3819); MariaDB makes it and
  leaves the row breaking the rule. A unique index over part of a column,
  which no model can declare, is not asked about and keeps the move
  destructive, and so does a CHECK naming the column other than as a quoted
  identifier, the way both servers print one. So does a CHECK naming, beside
  it, a text column under another collation once the run is done: the
  question's explicit `COLLATE` wins the comparison, but after the MODIFY the
  two columns' collations are both their own, and the server refuses to
  compare them (1267) unless one is a `_bin` collation -- refusing the MODIFY
  itself, on an empty table too, where the question said nothing broke. Each
  move is a MODIFY of its own, so the other column is held to the collation
  it has as the table stands as well: two columns both moving to one
  collation settle under it, but the first MODIFY finds the other still under
  its old one. A CHECK the model adds comes after every MODIFY and is held to
  the settled collations alone; one naming a column that moves to another
  character set is not asked at all, since the server will not read the
  column under a collation of a set it does not hold yet (1253), and stays
  destructive. For the same reason a unique index or primary key over two or
  more columns the run moves is not asked: between their MODIFYs it compares
  its rows under old and new collations at once, which no one `GROUP BY`
  describes, and each such move stays destructive naming the index. Nor is
  any move on a table that has a generated column: the snapshot marks the
  column generated without reading its expression, and one over a moving
  column can have the MODIFY refused (1267) or keep a stored value computed
  under the old collation.

The question and the statement it clears are not one step. A row written
between them that breaks the rule fails the statement instead; both servers
check a new CHECK or key against every row and leave the table as it was
(MySQL 3819, MariaDB 4025 for a CHECK -- on MariaDB while
`check_constraint_checks` is on, its default -- 1452 for a key), so the window
costs a failed run, not a table left half-changed. The cost is a full scan per
question, paid only by a run that has such a change to make, and for a key
one scan of each table: the parent's key is materialized once and each child
row looked up in it, so the question grows with the two tables' rows added,
not multiplied. The answers are shared between operations that ask the same
thing. A question the server will not answer -- past MySQL's
`max_execution_time` or MariaDB's `max_statement_time` (1969), or on a table
the user may not SELECT from -- leaves the operation at its worst, its
description ending `(the table could not be asked: <why>)`, so
`verify_schema()` still reports it. On SQLite the questions settle the rebuild
that adds a CHECK or a key, and are asked inside the run's `BEGIN IMMEDIATE`,
so no row can slip in between.

**Keys.** Which columns make the primary key is part of the diff. Moving it
is destructive: one `ALTER TABLE` that drops the old key and adds the new one
on the MySQL family, carrying any change to a column the key is made of, and
a table rebuild on SQLite. Until that is applied the database can hold two
rows the model calls one, so `save_changes()` looks at what each UPDATE and
DELETE it addresses by key reached. More than one row means the key does not
single a row out, and the save is rolled back with a `schema_error` naming the
table rather than reported as done. The MySQL family counts the rows an
UPDATE changed, not the rows it matched, so a second row that already held
the new values goes uncounted there -- and nothing was written to it that it
did not already hold.

**Order.** A diff is one sequence across every table rather than a list per
table, because the dependencies cross tables: a leftover table's foreign key
can hold up a kept table's `DROP INDEX`. Teardown runs outermost first --
triggers, then foreign keys, then the leftover tables (after any keys tying
them into a cycle), then indexes -- and build-up runs the other way: new
tables, column work and rebuilds, indexes, foreign keys, triggers. A recreated
index or foreign key is two operations, a drop in teardown and a create in
build-up, so an old definition is never still standing when column work needs
it gone. Where a kept foreign key rests on an index being dropped, the MySQL
family replaces that index in the same `ALTER TABLE` with the one InnoDB
would have made for itself. And where foreign keys must not be enforced while
an operation runs -- a SQLite rebuild, dropping tables caught in a cycle, a
key renamed in place on the MySQL family -- the operation says so in
`suspends_foreign_keys` rather than leaving the applier to infer it.

A foreign key is lifted the same way around a change to the type, length or
collation of a column at either end of it: dropped in teardown and added back
in build-up, at the severity of the column change. Neither server will change
such a column under a standing key -- MySQL refuses a type the other end does
not share, and MariaDB refuses to touch the column at all.

**A key is found by its name, then by its shape.** On the MySQL family a
declared key is the live key of its name. Failing that, where exactly one
live key no declared key names has its shape -- the same columns, target and
actions -- it is that key under another name: a schema another tool built, or
a key the model renamed. Renaming it is one additive operation, one
statement, `ALTER TABLE t DROP FOREIGN KEY old, ADD CONSTRAINT new FOREIGN KEY
... <actions>`, with `, RENAME INDEX old TO new` where InnoDB made the key's
index under its old name (which a DROP FOREIGN KEY leaves standing, and which
would otherwise be an undeclared index on the next run). It runs with the
session's `foreign_key_checks` at 0 for that statement alone and put back
after, on failure too, so the rows are not read again: the key being given up
enforced the same rule on them until the statement ran. Neither server has a
RENAME for a key, and both apply the clauses together or not at all. Where the
shape picks out no single key -- two live keys have it, or two declared keys
found under no name of their own do -- nothing is guessed: the key is added,
the live ones reported as not in the model, and the add says why. A key
renamed while a column under it is retyped is lifted instead, under its old
name, and goes back under its new one with its index renamed. SQLite names no
key and matches by shape alone, as before.

**Once the model covers a key, the index under the key's name goes.** InnoDB
makes an index for a key only while nothing else leads with the key's columns,
names it after the constraint, and takes it away by itself the moment something
does -- so a plan that created a declared index over a key's columns and then
renamed the key with `RENAME INDEX` named an index its own earlier statement
had removed (1176), and the first run failed. A schema restored from a dump has
the same index as an ordinary `KEY`, which stays: beside the declared one,
renamed with the key, hidden as the constraint's own. Nothing MySQL 8.4 reports
tells the two apart -- `SHOW CREATE TABLE`, `STATISTICS` and `INNODB_INDEXES`
are the same for both; MariaDB was not measured -- so the plan does not try to.
Where the model's primary key or a declared index leads with a key's columns,
an index under the key's name that has the shape InnoDB gives one -- not
unique, over exactly those columns, declared by nobody -- is neither renamed
nor kept. If this run creates the covering index, both happen in one statement,
`ALTER TABLE t ADD INDEX <declared> (...), DROP INDEX <key's name>`: the index
is there when it starts, whichever kind it is, and the key is covered when it
ends. If the covering index is already live, a plain `DROP INDEX`. That drop is
a widening, not destructive: the key stays enforced on the declared index,
which serves every lookup the other did, and a fresh build never had it -- so
an upgraded schema reaches the fresh shape without `allow_destructive`, and
`verify_schema()` reports the index until it has. Only the plain drop is an
operation of its own; folded into another statement it goes at that operation's
severity. A run that moves the primary key to lead with the key's columns is
the third case: `DROP PRIMARY KEY, ADD PRIMARY KEY` takes InnoDB's index away
as a `CREATE INDEX` does, so the `DROP INDEX` rides that statement. The covers
are asked in the order the plan runs them -- one already live, then the moved
primary key, then a declared index the run creates -- and a live cover has to
be an index a key can rest on, which one over a prefix of a column is not. What
it costs: a query that names the index with `FORCE INDEX` or `USE INDEX` fails
once it is gone, and has to name the declared one.

The same rule runs the other way where the model drops the index a key rests
on. With nothing else to cover the key, the drop also adds an index under the
key's name; with a declared index arriving for it, that would leave the two
side by side, so the drop goes in the creating statement instead and the key
moves straight across. That holds the drop until after the table's column
work, so where that work touches a column the index names, where the run moves
the primary key, where a key from another schema references the table, or
where the run creates another index under the dropped one's name -- which
needs the name free first -- the replacement is made as before and goes as the
declared index arrives. Where what arrives is the primary key, moved to lead
with the key's columns, the replacement goes in the statement that moves it.

A replacement that stays is named for the key as the model has it. A key the
same run renames is renamed by a statement that names no index, since none
stands under its old name; a replacement made under that old name was left
under a name no key carried, read next as an index nobody declared, and
proposed for a destructive drop the server refuses (1553). Under the model's
name it is the key's own once the rename has run, and where the run stops
between the two statements it is the index a key of the model's left behind,
which is already left alone. A replacement that goes again in the same run
keeps the live key's name, so that stopped halfway it is still read as that
key's own and taken away as one.

Comparing that index is a rules change, on the MySQL family only: its rules
number is 4 from v0.1.0-rc.15, and SQLite's stays 3. A database rc.14 recorded
holding such an index would otherwise match its record, and `ensure_schema()`
would skip what `verify_schema()` reports.

A table the same run creates has no key to lift, and its `CREATE` comes before
any existing table's column work -- so a key onto a column the run retypes named
that column as it still was, and the statement was refused (MySQL 3780, MariaDB
errno 150), taking the rest of the run with it. Such a table is created bare and
its foreign keys added after the column work, exactly as a table caught in a
dependency cycle already is.

On the MySQL family a new table's indexes are declared inside its
`CREATE TABLE`. Every statement commits on its own there, and a table created
by one statement and indexed by the next could be cut off between the two;
the next run then found an existing table missing a unique index, which is
destructive to create, and refused to finish the build. SQLite creates the
table inside the run's transaction and keeps its `CREATE INDEX` statements.

**Names.** Column, index and trigger names compare without regard to ASCII
case on every engine, and table names do too on SQLite and on servers that
fold them. The differ folds the same way, so renaming by case alone is no
change, and `validate()` refuses two names that differ only in case, since no
engine can hold both. A server that folds table names by its own character
set lower-cases more than ASCII, so a table name it would store differently is
refused, naming the spelling to declare instead.

Foreign key names fold where table names fold. A default name carries the
tables it joins as they were declared, so renaming those tables by case alone
changes the name by case alone -- and on a folding server that is the same
key, not one to drop and add again. On a server that keeps table names as
written, key names are still matched as written: whether such a server would
hold two keys whose names differ only in case was not tried, and matching them
apart is the answer that cannot drop the wrong one.

`validate()` also refuses a table name beginning `sqlite_` or `__schemata_`,
in any case and for every dialect. The first is SQLite's own namespace, which
it refuses to create a table in; the second is where this library keeps its
bookkeeping, and the reader hides both.

**Storage engines.** The engine a MySQL-family table is on is read, and a
model foreign key on or to a table whose engine does not enforce one --
anything but InnoDB -- is refused by `ensure_schema()` and `verify_schema()`
alike, naming the table and the engine. MyISAM, Aria and MEMORY accept
`FOREIGN KEY` and keep only an index, so the key was reported applied, never
existed, and drifted for ever. A table no model key touches is left on
whatever engine it is on.

**System-versioned tables.** MariaDB reports a table `WITH SYSTEM VERSIONING`
under a `TABLE_TYPE` of its own; it is a table and is read as one. What the
server will not do to it is add, change or drop a column, move its primary key,
or create a unique index over it, while `@@system_versioning_alter_history`
leaves the fate of the history unsaid (4119) -- a plain index, a foreign key, a
rename and a drop it allows. `ensure_schema()` and `verify_schema()` refuse such
a plan themselves, naming the table, the operations and that variable, rather
than letting the server refuse it partway through. Schemata does not set the
variable: whether the rows already in the history should read back under the new
definition is a claim about that data, and the session making the change is the
place to make it. The two columns holding the period are not the model's
business either -- left implicit the server never reports them, and declared by
name they are skipped, so neither spelling is proposed for dropping.

**Startup cost.** `verify_schema()` is only marginally cheaper than
`ensure_schema()`, because both pay the dominant cost of reading the live
schema. The real lever is a model fingerprint stored in `__schemata_meta`:
a matching hash means the live read is skipped entirely.

The live read itself costs a fixed number of statements on the MySQL family,
whatever the number of tables: each `information_schema` catalog is read once
for the whole schema and its rows grouped by table in the client. Read a table
at a time, a 28-table schema with 114 CHECKs took 117 statements and 90 ms on
MySQL 8.4 and 1.3 s on MariaDB 12.3; read once each, nine statements and 10 ms,
and eight and 45 ms, most of that MariaDB's scan of every schema for the keys
other schemas hold onto this one. No two catalogs are joined on the server.
MySQL keeps which table a CHECK is on in `TABLE_CONSTRAINTS` and its clause in
`CHECK_CONSTRAINTS`, and joining the two at a schema's scope took 90 to 120 ms
in every form of the join the pilot's report measured, and a Release build of
our own timed the same, where reading each alone costs 1 or 2 ms. So the two are
read apart and matched by the constraint's name, which MySQL keeps unique in a
schema, and only `TABLE_CONSTRAINTS` rows of type CHECK are matched: the old
join by name alone gave a table whose unique index shared a CHECK's name that
CHECK as well. MariaDB's `CHECK_CONSTRAINTS` names the table itself. A foreign
key's rules and its columns are read apart the same way, because MariaDB took 40
to 80 ms to join `KEY_COLUMN_USAGE` and `REFERENTIAL_CONSTRAINTS` where each
costs one or two. `list_tables()` is the table list alone, one statement.

The hash covers the rules as well as the model. A recorded fingerprint says the
database was found in line with the model by the release that recorded it, and
a release that reads or compares a schema differently can disagree about the
same database. So the fingerprint starts with a rules number, bumped with any
such change -- per engine family, where the change is one engine's: each
database pays one live read on the first run of that release, and a table the
new rules find wanting is reported by `ensure_schema()` rather than trusted
past. `verify_schema()` never consults the fingerprint.

The hash is taken for one engine, which is why `fingerprint()` takes a
`Dialect` and `ensure_schema()` hands it the connection's own. Three
properties are hashed only where they are emitted: `Table::strict` on SQLite,
`default_collation()` on the MySQL family, and a `collation()` mapping on the
dialect it names. Until v0.1.0-rc.14 all three were hashed everywhere, and a
MySQL database read its whole live schema and rewrote `__schemata_meta`
because a model had marked a table STRICT or said what an alias meant on
SQLite -- about 0.3 s per schema for a line that engine could never hold.

SQLite is given less of a column than the servers are, and is hashed on no
more than it is given. Every integer width is `INTEGER` there, STRICT or not,
so a column's type is hashed as its signedness -- which the `CHECK (col >= 0)`
beside an unsigned one does depend on -- and not its width; `real32` and
`real` are both `REAL`; a date and a timestamp are both `TEXT`. A
timestamp's digits and a blob's length and padding are not hashed there at
all. The differ folds or skips every one of these on SQLite already, so a
model differing in one of them is one schema to it.

What SQLite does tell apart stays hashed there, even where the type name is
the same: a boolean, `INTEGER` too, is not an integer to the emitter; a text
column carries its collation through a rebuild where a date does not, and its
length and padding are `VARCHAR(n)` against `CHAR(n)`. A property left hashed
where it turns out not to matter costs that engine a needless read at worst,
never a skipped migration.

That was not a rules change, and the rules number stayed at 3 (it is 4 on
the MySQL family since v0.1.0-rc.15, for the index under a covered key's name;
SQLite is still at 3): nothing is read or compared differently, only hashed.
Each set of SQLite types hashes under the member most models already use --
int64, uint64, real, timestamp -- so a model using none of what is gated
hashes exactly as it did, and only a database whose model uses some is read
again. One model hashes differently on two engines, which costs nothing: a
fingerprint is only ever compared with the record in the database it was
computed for.

### D5 -- Backends are chosen at link time

Four archives:

    sch_core.lib      shared: model, query, differ, context. No vendor headers.
    sch_sqlite.lib    SQLite
    sch_mysql.lib     Oracle MySQL client
    sch_mariadb.lib   MariaDB Connector/C

Include the header for the engine you want, link the matching archive. There
are no `SCHEMATA_*` preprocessor switches in any public header: the backend
you get is the archive you link, and including a backend header without
linking it is a link error naming the missing factory.

`sch_mysql` and `sch_mariadb` are built from the same source. Both client
libraries export the same `mysql_*` API; only the linked library and a
flavour define separate them.

That makes them alternatives: a binary links one or the other, never both.
Two import libraries defining the same functions do not coexist. The linker
binds every `mysql_*` call to whichever library it reads first, so a binary
holding both archives sends one driver's calls into the other's client
without a word -- and this project's own test executable did exactly that,
running its MariaDB suite against Oracle's client for as long as it linked
both. The combination is refused now, twice: CMake stops while generating,
because the two archives carry different values of the compatible interface
property `SCHEMATA_MYSQL_FAMILY_CLIENT`, and a build outside CMake meets a
duplicate symbol named for the problem.

Nothing is lost by choosing. The dialect follows the server version rather
than the archive, so either archive reaches either server; choose by which
client library you are prepared to ship. The scaffold CLI links Oracle's
client where it was built and MariaDB Connector/C otherwise, and serves
`mysql://` and `mariadb://` through whichever it has.

The core is a separate archive rather than folded into each engine so a
project can link two backends at once -- testing against SQLite while
production runs MySQL, or migrating between them -- without duplicate
symbols.

### D6 -- Platform agnostic

No `#ifdef _WIN32` anywhere. Windows, Linux and macOS are all first class.
Linking the vendor client directly, rather than resolving its symbols at
runtime, is what makes this possible: `dlopen`/`LoadLibrary` would have been
the only platform-specific code in the library.

Vendor files are never shipped or committed. The implementer supplies them;
`vendor/` is gitignored and exists for local development only.

### D7 -- Standard types only

Three aliases: two for `chrono`, because the underlying spellings are
unreasonable, and `Blob` for `std::vector<std::byte>`, which is merely long.
Everything else is a standard type.

| C++ | MySQL / MariaDB | SQLite |
|---|---|---|
| `bool` | `TINYINT(1)` | `INTEGER` |
| `int8_t` / `int16_t` / `int32_t` / `int64_t` | `TINYINT` / `SMALLINT` / `INT` / `BIGINT` | `INTEGER` |
| `uint8_t` ... `uint64_t` | the same, `UNSIGNED` | `INTEGER` with `CHECK (>= 0)`; a value above 2^63 is refused |
| `float` / `double` | `FLOAT` / `DOUBLE` | `REAL` |
| `double` with `.decimal(p, s)` | `DECIMAL(p,s)` | `DECIMAL(p,s)`, not enforced |
| `std::string` | `VARCHAR(n)`, or `TEXT` / `MEDIUMTEXT` / `LONGTEXT` by length; `CHAR(n)` with `fixed_length()` | `VARCHAR(n)` or `TEXT` |
| `std::string` with `one_of(...)` | `ENUM(...)` | `VARCHAR(n)` with `CHECK (... IN (...))` |
| `schemata::Blob` | `VARBINARY(n)`, or `BLOB` / `MEDIUMBLOB` / `LONGBLOB` by length; `BINARY(n)` with `fixed_length()` | `BLOB` |
| `std::optional<T>` | nullable `T` | nullable `T` |
| `schemata::timestamp` | `DATETIME(6)`, or `DATETIME(p)` with `precision(p)` | `TEXT`, ISO-8601 UTC |
| `schemata::date` | `DATE` | `TEXT` |

Enums and user types go through `ValueConverter<T>` rather than becoming
library types.

**Reading a column Schemata did not declare.** The table above is what
Schemata writes. A database it is pointed at, or scaffolded from, can declare
more, and two cases have a rule of their own.

`TINYINT(1)` is how both servers spell a boolean, and it holds any number from
-128 to 127. It scaffolds to `bool`, because an integer member would make the
model emit `TINYINT` and `MODIFY` the application's column. A stored value
other than 0 or 1 is refused when read into a `bool`, with a
`conversion_error` naming the column and the value, rather than read as
`true` -- which the next save would write back as 1. A column that really
holds other numbers is mapped as `std::int8_t`.

SQLite keeps an affinity rather than a type, and `DATETIME`, `DATE`, `BOOLEAN`
and `DECIMAL` all have the same one. The scaffolder maps what the column was
declared as instead (`declared_column_type`): `DATETIME` and `TIMESTAMP` to
`schemata::timestamp`, `DATE` to `schemata::date`, `BOOLEAN` and `BOOL` to
`bool`, `DECIMAL` and `NUMERIC` to a `double` with `.decimal()`, and any other
name -- `TIME`, `JSON`, `UUID`, `ANY`, or no type at all -- to `std::string`.
The differ accepts either reading of such a column, so a scaffolded model does
not drift against the database it came from. What is stored still has to be
what the member reads: text in a `DECIMAL` or `BOOLEAN` column that is not a
number, or in a `DATETIME` column that is not a timestamp, is refused when read
rather than bent into one.

`BIT(n)` on the MySQL family is a run of bits rather than a number, and both
servers send one as bytes, most significant first. It is read as the narrowest
unsigned integer that holds `n` bits, which inserts, reads back and matches the
column it was scaffolded from. Fetched into an integer buffer instead -- the
obvious reading -- MySQL's client leaves the buffer untouched and every value
comes back as zero, while MariaDB's copies the bytes in as they are, so
`BIT(12)`'s `0x0F 0xFF` became 65295 on a little-endian host rather than 4095.

**A CHECK is raw SQL, and is compared on what it means.** `.check("level >= 1")`
on a column, `e.check(name, "ends_at IS NULL OR ends_at >= starts_at")` over the
row. Raw for the reason `default_sql()` is raw, and under the same rule: it is
part of the schema, so it comes from the model and never from input. There is
no expression type behind it because the one this library has renders every
value as a bound parameter, and DDL takes no parameters -- a CHECK has to say
`>= 1`, not `>= ?`.

Which makes comparison the hard half. No engine keeps the expression it was
given: MySQL and MariaDB store the parse tree printed back out -- their own
quoting, their own keyword case, a `_utf8mb4` introducer before every string
literal, brackets around every operator -- and SQLite keeps the text verbatim,
which means it keeps whatever a hand-written migration happened to type. So
`level >= 1` is stored three ways by three engines and none of them is the way
it was written. Comparing that text would have the differ propose adding a
constraint the table already has, on every run, for ever; on SQLite that means
copying the whole table each time. Both sides are therefore parsed and printed
again in one canonical form -- identifiers unquoted and folded, keywords
folded, introducers dropped, every operator parenthesised whether it needed it
or not -- and the canonical forms are compared. That is also what lets a model
adopt a database whose CHECKs somebody else wrote, in somebody else's style,
without proposing to restate them.

A string literal is read as the engine reads it. On MySQL and MariaDB a
backslash in one escapes the character after it, and the servers print a
literal back in those escapes: `'it''s'` comes back `'it\'s'`. So on the MySQL
family both sides are tokenised with the server's escapes, and the model's
`'it''s'` and the server's `'it\'s'` are one value, as are `'a\\b'` written and
printed. MySQL's catalog adds a layer of its own: `CHECK_CLAUSE` escapes the
printed expression once more, every quote and backslash behind a backslash,
so `x <> ''` is catalogued as `` (`x` <> _utf8mb4\'\') ``. The reader takes that
layer off -- the escapes an ENUM's `COLUMN_TYPE` uses, measured on both servers
-- where every quote in the clause is escaped, which is how it tells the
layer is there; MariaDB's clause has none. Read raw, a rule holding a literal
never matched the model's on MySQL, and `ensure_schema()` added it again on
every run, to be refused as a duplicate name.

The model's side is SQL for the session the run sends it through, so it is
read the way that session reads it: with the escapes, unless the session's
`sql_mode` holds `NO_BACKSLASH_ESCAPES`, which each run reads once, with the
schema. The server's side is read with them either way -- both servers print
a stored literal escaped whatever the mode -- so the model's `'a\b'`, three
characters under that mode, is the server's `'a\\b'`. MySQL 8.4 reads that
print back under the mode of whichever session opens the table, so what it
enforces for a backslash in a CHECK written under `NO_BACKSLASH_ESCAPES`
depends on who opened the table first; MariaDB holds the value it was given.
`validate()`, which knows no session, assumes the default mode.

Introducers are dropped from both sides but one: `_binary`, which makes the
literal a byte string and the comparison a byte comparison, so it is part of
the rule, and both servers keep it as written. A literal a server keeps in
another spelling cannot be compared at all: MySQL stores a hex or bit literal
(`x'61'`, `0x61`, `b'1100001'`, `0b1100001`) as `0x61` and a national one
(`N'a'`) as `_utf8mb3'a'`, and MariaDB all five as `'a'`. `validate()`
refuses them on the MySQL family and asks for a plain string or number,
rather than let the rule read as drift on every run. It reads them as the
servers do: the letter of a quoted form in either case, and `0x` and `0b` in
lower case only, followed by digits of their base alone -- `0X61` is a column
name there.

An expression the parser does not know -- `CASE`, a subquery, a cast -- falls
back to its flat token stream. That direction costs a rebuild nothing needed
and says so out loud; the other direction, two different rules reducing to one,
would be a wrong answer from `verify_schema()` and is never taken.

Top-level `AND` is the one piece of structure compared across constraints
rather than within one. `CHECK (x >= 0) CHECK (x <= 10)` and
`CHECK (x >= 0 AND x <= 10)` refuse exactly the same rows -- a row passes a
CHECK unless the expression is false, and a conjunction is false exactly when
one of its terms is -- so a table's constraints are split into their terms, a
declared CHECK is present when every one of its terms is, and a rebuild loses a
constraint only when one of its terms is enforced by nothing in the model.
Nothing else is split: `OR`, `NOT`, and an `AND` beneath either, stay whole.

On SQLite one of those terms means a type. `<column> >= 0` beside an INTEGER is
how an unsigned member is written, and the reader, which has no model, reads
every such CHECK as an unsigned column. The model settles it before anything is
compared: a signed member the model holds to `>= 0` itself -- on the column or
over the row -- is signed, with a CHECK; an unsigned member whose table refuses
negatives in a larger rule is unsigned. A member the model says nothing about
keeps what the reader saw, so a rule nobody declared is still left alone.

On the MySQL family a column's own CHECK is named `CK_<table>_<column>`
however it arrives: `CREATE TABLE` writes it as a named table constraint
rather than beside the column, where the server would name it, and the
definition an `ADD COLUMN` or a `MODIFY COLUMN` gives the column leaves it
out -- MySQL added another copy on every MODIFY. On MariaDB a CHECK written
beside a column is the column's own, named after it, and a MODIFY without it
drops it; there the definition carries the live clause, as the server printed
it, whatever the model says about the column, and the model's rule, where it
is another, is added beside it as a constraint of its own. Carrying the
model's instead dropped the live rule where the model had none and replaced
it without a word where it had another. The name is for people; a table under
the server's names matches all the same. Two CHECKs of one name are refused by
`validate()` where the server would refuse the second: across the schema on
MySQL, within a table on MariaDB -- and on SQLite, whose `retire_check()` goes
by the name, where only a table's CHECKs are named: SQLite keeps a column's
own beside it, unnamed.

Adding one is a question for the table, because rows already there may break
it; see "Asking the rows" under D4. A CHECK the model does not declare is
never proposed for dropping: rule 3 below, the same stance taken towards an
index no model could declare. MySQL before 8.0.16 is
refused outright rather than trusted, because it parses a CHECK and enforces
nothing -- silently, which is the worst way for a feature to be missing.

**An insert writes every mapped column**, bar a generated key, so a column's
`default_sql()` never applies to a row Schemata inserts. An empty
`std::optional` is written as NULL and a plain member as whatever it holds;
the default fills rows other code inserts, and the rows already there when the
column is added. The obvious alternative, leaving an empty optional out of the
INSERT so that the default applies, was turned down: it would leave no way to
insert NULL into a nullable column that has a default, and `std::nullopt` would
mean "NULL" on an UPDATE and "whatever the schema says" on an INSERT. A member
that should carry the default on a Schemata insert is initialised to it, which
is what the scaffolder does with a literal default.

**A database default becomes a member's starting value.** That is the reason:
a row inserted through a scaffolded entity
never saw its database's defaults, because the member started value-initialised
and a new row got `is_active` 0 and `status` `''` where the application's own
INSERT got 1 and `'new'`. A default that is a plain literal -- a number, a quoted
string, `TRUE` or `FALSE` -- is therefore emitted as the member's initialiser,
and only where the member's type holds it exactly. What the database works out
for itself, `CURRENT_TIMESTAMP` and every other expression, is not a value C++
can start with: the member stays value-initialised and carries a comment saying
so. Either way the default is still declared on the column, so the schema the
model asks for is unchanged.

**What the scaffold refuses, and what it leaves out.** The scaffolder's job is
to turn a database into a model the rest of the library accepts, so before it
writes a file it builds the model those files would register and runs
`Model::validate()` over it. A schema that cannot be mapped is refused with
every problem listed at once -- a table with no primary key, a `DECIMAL` wider
than a `double` can carry -- rather than scaffolded into a model whose first
`validate()` in the consumer's program refuses it, a compile and a link away
from the database that caused it.

Where the offending part can be left out safely, it is left out instead of
refusing the rest. A virtual table and the shadow tables its module owns get no
entity, since no model can create or change one. A generated column gets no
member: the servers refuse an INSERT that names one (MySQL 3105, MariaDB 1906)
and a model has no read-only column, so mapping it would mean no row of that
table could be written at all. An index over an expression, over a column the
table does not report, or over unbounded text on the MySQL family -- which
those servers index only by a prefix a model cannot declare -- is not declared.
Nor is a foreign key onto a table this run does not scaffold, which would
otherwise emit `belongs_to<User>` against a `User.h` that was never written:
scaffolding one table of a database is ordinary, so that is a comment rather
than a refusal. Each of these leaves a comment in the generated source where
the thing would have been, and `scaffold::omissions()` returns the same list,
which the CLI writes to stderr.

The differ keeps the other half of that bargain. It does not propose dropping a
generated column, and `drop_extra_tables` does not propose dropping a virtual
table or one of the shadow tables a module keeps its data in: no model can
declare any of them, so every model reads as having dropped them, and dropping
a shadow table leaves the virtual table that owns it corrupt. Like an index no
model can express, they are left out of the diff rather than reported as drift
nobody can heal.

### A retired table goes with the tables no model declares, after the keys onto it

`Model::retire_table()` answers the other half of `drop_extra_tables`. That
option drops every table the model leaves out, which on a shared database is
far too much, so it is off; a table the application stopped using then stays
wherever it was ever created. A retirement names the one table, and a run
drops it wherever it is present: an ordinary `drop_table`, destructive as
every drop of a table is, and not proposed where the table is absent, so a
model that retires a table it never had costs one read and changes nothing.
The names are hashed into the fingerprint only when there are any, sorted,
as a retired CHECK's are: a model retiring nothing hashes as it always did,
and adding a retirement moves the fingerprint so the next run reads the
database instead of trusting the record.

The drop takes its place among the extra tables' drops, and in their order --
children first among the tables going, a cycle's keys broken first -- which
already comes after the kept tables' teardown: a key a kept table holds onto
the retired one is not in the model, so the kept table's own diff drops it,
at an earlier rank on the servers. On SQLite that key comes off by rebuilding
the kept table, which ranks after the drops; the rebuild runs with
enforcement off, so either order would go through, but a retired table a
kept table references is ranked after the rebuilds all the same, so the plan
reads as it runs on the servers. A key from a table the model does not
declare, and the run leaves standing, is the one case no order can mend: the
key is not the model's to drop, and the DROP would fail partway through a plan
the MySQL family has already committed part of. It is refused before anything
runs, naming each such key. One from another schema is refused as for any
table dropped (`guard_inbound_keys`).

Only the model's own schema: tables live in one schema, and aliases name the
schemas keys reach into, which are other models' to retire. And not a SQLite
shadow table on its own: an FTS table's `_data`, `_idx` and the rest go with
the virtual table owning them, and dropped alone would leave it broken, so a
retirement naming one has no effect. The virtual table is what is retired.

### D8 -- Identifiers are the injection surface

SQL cannot parameterise a table or column name. Identifiers are therefore
the only place text reaches the server as syntax rather than as data.

Schemata closes this structurally: every identifier is delimiter-quoted on
emit, by the one `quote_identifier()`. Most originate in the model. These
public APIs take one from the caller instead, and each goes through the same
`quote_identifier()` as the model's names:

- `insert_rows()` and `upsert_rows()`, and their `Context` forwarders, which
  write to a table no entity need map: the table and column names.
- `select_rows()`, `for_each_row()`, `count_rows()`, `max_of()`,
  `insert_row()`, `update_rows()` and `delete_rows()`, and their `Context`
  forwarders, which read and write a table by name: the table, the columns
  read, written or assigned, `max_of()`'s column, and every column a
  `RowFilter` from `where::` names or an `OrderBy` sorts by.
- `TableTarget::schema` -- of `BulkOptions`, `ReadOptions` and the writes by
  name -- or the name its alias is bound to in `TableTarget::schema_bindings`:
  the schema name, qualifying the table.
- `driver::Connection::savepoint()`, `release_savepoint()` and
  `rollback_to()`, and the `Context` calls of the same names that reach them:
  the savepoint name.
- `ensure_database()`: the database name.
- `copy_schema()`: both schema names; `DiffOptions::backup_schema`, and the
  name `DiffOptions::backup` builds from the target's: the copy's schema name.
- `Model::retire_table()`: the table name, in the `DROP TABLE` that retires
  it, held to `identifier_problem()` by `validate()`.
- The target schema of `DiffOptions::schema` (`ensure_schema()`) and
  `MigrateOptions::schema` (`migrate()`), and the `schema` argument of
  `verify_schema()` (free and on `Context`), `read_schema()`,
  `recorded_fingerprint()`, `applied_migrations()`, `pending_migrations()` and
  `missing_migrations()`: the schema name, sent as `USE`.
- `SchemaBinding::name` in `DiffOptions::schema_bindings`: the schema name, in
  the `REFERENCES` of a key into it.
- The DDL builders of `<schemata/sql/ddl.h>` that take a name as a string --
  `drop_table_sql()`, `rename_table_sql()`, `drop_index_sql()`,
  `drop_column_sql()`, `drop_trigger_sql()`, `drop_foreign_key_sql()`,
  `add_check_sql()`, `drop_check_sql()`, and the table argument of the rest.

Every call there that sends a statement refuses an empty name or one holding
a NUL as the caller's mistake, before the name is sent, rather than letting
`quote_identifier()` report it as a defect in the model: the tables and
columns of the bulk writes and of the reads and writes by name, and the
savepoints, with `query_build_error`, the schema and database names -- a
`TableTarget`'s schema among them -- with `schema_error`, as
`identifier_problem()` finds them (an empty target schema is not a name: it
means the session's own). The DDL builders only
produce text, and leave it to `quote_identifier()`'s `std::invalid_argument`.
Values are bound, always; there is no interpolation path in the query API at
all.

A name the library makes up -- `FK_`, `IX_`, `UX_` and `CK_`, built from table
and column names -- is held to 64 characters on every engine, SQLite included,
so the name a model produces does not depend on which engine it meets. One that
would be longer keeps its first 55 characters and gains `_` and eight hex digits
of a hash of the whole, so two long names that start alike stay apart. A name
the model spells out is never shortened: it is refused, because a caller who
chose it is owed the name they chose or an error.

### D9 -- Connection pool, not thread pool

Schemata does not own threads. An async or thread-pool API would infect
every signature for no benefit: the real concurrency problem is which
connection a statement runs on, not where threads come from.

- `ConnectionPool` -- min/max, idle eviction, liveness validation on
  checkout, RAII leases. MySQL closes idle connections after `wait_timeout`
  (8h default), so validation is what makes the pool correct rather than
  merely convenient.
- `Context` is single-thread-affine, exactly like EF's `DbContext`. Cheap to
  construct, holds one lease, documented as not thread-safe. Change tracking
  is inherently per-context state; any other rule would require locking the
  hot path.
- SQLite gets WAL and a busy timeout enabled on connect. Without WAL, any
  concurrency at all fails with `SQLITE_BUSY`.
- The busy timeout is a wait, not a queue. SQLite's busy handler sleeps and
  tries again rather than taking a place in any line, so beside a co-tenant
  that writes continuously -- another process on the same file -- a writer can
  lose every try until its timeout runs out. A trial measured it: beside an
  application committing about 600 times a second, the 5 s default ran out
  five times in one 330 s run and twice in another, and 20 s not at all. Code
  that writes beside another process has to be prepared to retry, and
  `lock_timeout` is what to catch. It covers `SQLITE_BUSY` and `SQLITE_LOCKED` in
  every extended form, and 1205 on the MySQL family, which is the same
  condition there. Plain `SQLITE_LOCKED` alone says `retryable()` false: it is
  a conflict within the connection -- a `DROP TABLE` while a read of the table
  is open on it -- that no other connection ends, so a retry loop would spin.
  It is a `query_error`, so a handler written before it still catches it, and
  it says nothing about the transaction:
  `Connection::transaction_loss()` still says whether a 1205 took that with it.
- Some `SQLITE_BUSY` is not contention a timeout waits out. SQLite documents
  three cases in WAL mode: another connection holding the file in exclusive
  locking mode; the last connection closing, which takes an exclusive lock
  while it removes the WAL and shared-memory files; and recovery, when the
  first connection after one that crashed rebuilds the shared-memory index
  under an exclusive lock. A trial killing writers mid-commit saw one
  `BEGIN IMMEDIATE` refused despite a 10 s timeout. Recovery is the likely
  cause there, though it was not traced.

### D10 -- C++20

The floor is set by `<format>` and the `<chrono>` calendar types, not by the
language: MSVC 19.29, GCC 13, Clang 17. Modules are skipped; headers are
structured so modules remain possible later.

### D11 -- Errors are exceptions, with a typed hierarchy

C++20 has no `std::expected`, so a result type would have to be hand-rolled
and would then appear in the return type of every fallible function -- which
is most of them. That cuts against D7.

The real objection to exceptions here is that a constraint violation is an
*expected* outcome rather than an exceptional one. That is true, and the
answer is API shape rather than return types: operations whose failure is
routine are spelled so that failure is not an error at all. `find()` returns
`std::optional<T>` rather than throwing when a row is absent. Only genuine
faults raise.

The hierarchy is fine-grained so catching precisely is possible without
inspecting message strings or native codes:

    error
      database_error          carries dialect, native code, SQLSTATE
        connection_error
        query_error
          lock_timeout        waited for a lock and gave up; retry the statement
          deadlock            InnoDB's victim; the transaction is gone, retry it
        constraint_violation
          unique_violation
          foreign_key_violation
          not_null_violation
          check_violation
      query_build_error       refused before anything reached the server
      conversion_error        a stored value the mapped C++ type cannot hold
      schema_error            a schema or migration history that cannot be changed as asked
      migration_error         migrate() called inside the caller's transaction

`query_build_error` is the one most code meets first. It is Schemata refusing
a statement, where `query_error` is the server refusing one: a predicate over
a member the model does not map, a grouped query the engines would answer
differently, a comparand that does not fit its column, a date no engine could
read back, a transaction that is not open. It carries no native code because
no engine was involved.

`conversion_error` is the reading half of that last kind: a value already
stored that cannot be read as its column's type -- a `0000-00-00` left in a
date column by another writer, text in a `DECIMAL` column, a 5 in a column
mapped to `bool`. It names the column it came from. It is not a
`query_build_error`, because the query did reach the server. The date parsers
used to raise `std::invalid_argument` for it, so one such row escaped every
handler for `error` and took a whole-table read down with it.

`connection_error` is a connection that could not be made or was lost, and
nothing else, because it is what a caller reconnects on. MySQL's 1044, 1045
and 1049 -- a privilege refused, a database not there -- are one while
connecting, and a `query_error` on a statement: the session is still there to
run the next one, and a caller that reconnected on them would be refused
again, for ever. SQLite's `CANTOPEN`, `NOTADB`, `PERM` and `AUTH` split the
same way, at open and on a statement. Opening reads the file's header in every
mode, read-only and without WAL included, so a file that is no database is
refused there and not by the first statement.

`lock_timeout` and `deadlock` are the two failures that running the same work
again can cure, and `database_error::retryable()` says so of each, and of no
other -- a loop can ask it rather than list types or native codes. They differ
in what the work is. A deadlock took the whole transaction with it, so the
retry is the transaction from its start; a lock-wait timeout failed only its
statement unless `innodb_rollback_on_timeout` is on, and on SQLite the statement
never ran. `Connection::transaction_loss()` says which, for a transaction
`begin()` opened. Both are `query_error`s, which is what each was raised as
before it had a name, so the handlers written then still catch them.

`constraint_violation` and its subtypes are **normalised across engines**:
the same logical violation raises the same C++ type from SQLite, MySQL and
MariaDB, which report entirely unrelated numbers for it. The native code and
SQLSTATE remain available on the exception, because engines invent codes
faster than any mapping can track.

Programmer errors -- a malformed identifier, a parameter index out of range
-- throw `std::invalid_argument` and the like, distinct from database faults.

### D12 -- Carry it faithfully, never invent it, make a gap loud

Some column properties are meaningful, engine-specific, and destroyed by
regeneration. Collation is the first; character set, storage engine and row
format have the same shape.

Two things are true of all of them at once, and they pull in opposite
directions.

**A portable vocabulary would be a lie.** A `case_sensitive` /
`case_insensitive` enum collapses `utf8mb4_0900_ai_ci`,
`utf8mb4_unicode_ci` and `utf8mb4_uca1400_ai_ci` into one value -- three
collations that are all case-insensitive and sort differently from each
other. The next `ensure_schema` would then propose rewriting every column
that used the "wrong" one, which is phantom drift arriving by a new route.
Nor can the correspondence be inferred: MariaDB has no
`utf8mb4_0900_ai_ci` at all, and SQLite's `NOCASE` folds the 26 ASCII
letters and nothing else, so it behaves like an accent-insensitive
collation for ASCII names and does not for `Ärger`.

**But a value the library does not carry is a value it destroys.** Verified
on MySQL 8.4.8: `ALTER TABLE ... MODIFY COLUMN` resets a column's collation
to the table default whenever the statement does not name one. So a
`token_hash` pinned to `utf8mb4_bin` becomes case-insensitive because
somebody lengthened a neighbouring column. The SQLite rebuild is worse
again, since it regenerates `CREATE TABLE` from the model: everything the
regenerated statement does not say is gone when it finishes.

The resolution is that **the equivalence between two engines' collations is
a claim about the data, not about the engines**, and only its owner can
make it. So:

1. **Never guess.** Schemata ships no mappings. The model declares aliases
   and says what each engine calls them.
2. **Never destroy.** A column the model says nothing about keeps whatever
   the database gave it, through a `MODIFY` and through a rebuild -- the
   same treatment triggers already get.
3. **Never go quiet.** A model that names a collation for one engine and
   not another is refused by `validate()`, one message per alias, naming a
   column that wants it and the line that would answer it.

```cpp
m.collation("ci", Dialect::mysql,   "utf8mb4_0900_ai_ci")
 .collation("ci", Dialect::mariadb, "utf8mb4_uca1400_ai_ci")
 .collation("ci", Dialect::sqlite,  "NOCASE");

e.prop("account_name", &A::account_name).max_length(64).collation("ci");
```

**What a rebuild does about the rest of the statement.** A table Schemata did
not write says things no model can: a CHECK the model does not declare, a
UNIQUE constraint, a generated column, `DEFERRABLE INITIALLY DEFERRED`, an
`ON CONFLICT` clause, `WITHOUT ROWID`, `STRICT`, an index over an expression
or over some of the rows. The same three rules, in the same order:

1. **Carried, where carrying is cheap and exact.** A declared type the model
   spells differently -- `NUMERIC(10,2)`, `DATE`, `TIMESTAMP`, `NVARCHAR(30)`
   -- is written back as the database spelled it, because SQLite keeps that
   text and other readers go by it: Python's `PARSE_DECLTYPES` turns a `DATE`
   column into a `date`. Only where both sides already agree about the type,
   so a model that changed one still changes it. An index's `DESC` and
   `COLLATE` are carried the same way, for an index that is otherwise exactly
   the model's.
2. **Refused, naming what would be lost.** Everything else on that list. The
   rebuild is `destructive` however harmless its reasons were -- relaxing one
   `NOT NULL` is widening, and losing a CHECK nothing in the model accounts
   for is not --
   and its description names each clause, so `allow_destructive` is a decision
   about a named loss rather than a blanket one.
3. **Left alone where the model cannot see it at all.** An index no model
   could declare is not proposed for dropping and is not counted as drift; it
   is only named when a rebuild would lose it.

A collation is the second thing that reaches the server as syntax rather
than as data, and unlike an identifier it cannot be portably quoted -- MySQL
takes a bare word or a string literal, SQLite only a bare word. It is
therefore closed the same way D8 closes identifiers: structurally. A
collation name is a bare word of letters, digits and underscores, refused at
the point it is declared and again before it is written.

## Known divergences between engines

Differences Schemata does **not** paper over, listed so they are a decision
rather than a surprise.

### String comparison follows the engine, not the library

`where(col(&User::email) == "Bob@example.com")` is case-sensitive on SQLite
and follows the column's collation on MySQL and MariaDB, which for the usual
`utf8mb4_..._ci` default means case-insensitive. Identical code therefore
matches on one engine and misses on the other.

Closing this would mean emitting an explicit `COLLATE` on every string
comparison, which overrides what the schema author chose and defeats any
index on the column. The honest fix belongs in the schema: declare the
collation you want on the column, with `.collation()` and the per-dialect
mappings of D12. The library will carry what you declare and will not
invent what you do not.

### A text key `include()` follows is compared twice, by two rules

`include()` asks the engine for the related rows with `IN (...)` and then
attributes each row to an entity in C++, by value. The engine compares under
the column's collation; C++ compares bytes. For an integer key the two always
agree. For a text key on the MySQL family they do not: `utf8mb4_..._ci`
ignores case and accents, and a PAD SPACE collation ignores trailing spaces,
so a query can return a row whose key is not one of the values asked for.

There is no way to say which entity such a row belongs to, and guessing would
file a child under the wrong parent -- so it is refused with a message naming
the collation, rather than dropped. SQLite compares text as bytes and simply
returns nothing, which is the same relationship reading as empty.

The fix in a schema is either a key that is not text, or a binary or
case-sensitive collation on the key column -- which is the real gap below.

### A narrowed timestamp is narrow only on the MySQL family

`precision(n)` asks for `DATETIME(n)`, and the MySQL family rounds on the way
in: a value written to a `DATETIME(3)` column comes back with three digits.
SQLite stores a timestamp as `TEXT` in a fixed format and the library writes
all six digits whatever the column declares, so the same model keeps more
there than it asked for.

Emulating it would mean rounding in the value layer, which does not know what
column a value is going to -- and rounding on read would then disagree with
anything else reading the same file. So the precision is compared only where
an engine enforces it; on SQLite it is a statement of intent that survives
into a scaffold.

The same argument in reverse is why `DECIMAL(p,s)` *is* compared on both:
SQLite does not enforce it either, but it does keep the declared text, so a
mismatch there is a real difference between what the schema says and what the
model asks for.

### `CHAR(n)` pads on the MySQL family and does not on SQLite

`fixed_length()` asks for `CHAR(n)` or `BINARY(n)`, and only one engine
implements the padding. MySQL and MariaDB pad a `CHAR` to `n` on the way in
and strip trailing spaces on the way out, so `'GB '` and `'GB'` come back
identical; `BINARY(n)` pads with zero bytes and does not strip them. SQLite
stores exactly what it was handed whatever the declared type says.

Not something to paper over, because the papering would have to happen on
every read and would then be wrong for anyone reading the same database with
another tool. A column whose values are genuinely all the same length behaves
the same on all three; one whose values are not is relying on padding, which
is a thing only two of the three do.

### An UPDATE that changes nothing moves `on_update_now` only on SQLite

MySQL and MariaDB move an `ON UPDATE CURRENT_TIMESTAMP` column only when the
UPDATE changes a value in the row. SQLite has no such clause, and the trigger
standing in for it fires on any UPDATE that leaves the column as it was -- so
`UPDATE t SET title = title` moves the timestamp there and nowhere else.

A statement that sets the column *itself* is the same divergence read the
other way, and it is easy to get backwards. `UPDATE t SET updated_at =
updated_at` names the column, which is all MySQL and MariaDB need to leave it
alone. A trigger sees the row before and the row after and nothing of the
statement that produced them, so on SQLite assigning the value the column
already holds is indistinguishable from not assigning it, and the trigger
overwrites it. Assigning a *different* value is kept on all three, which is
what the clause is for.

Left as it is on purpose. Closing it would take a trigger that compares every
other column of the row -- a different statement for every table, wrong again
the moment a column is added. Both halves are pinned by tests so neither can
change quietly.

A column holding NULL is *not* part of this. The trigger tested `NEW.c =
OLD.c`, which is NULL rather than true when the column is NULL, so a
maintained timestamp that began empty stayed empty for the life of the row
while the servers stamped it. It says `IS` now, and a database an older
release built is healed on the first run that reads its schema -- additively,
with no opt-in, because the fingerprint of any model using the clause changed
with the text.

### MySQL cannot give a TEXT or BLOB column a default, at any version

Not a version gate, though it looks like one. MySQL's manual allows a default
on these types only when it is "written as an expression", and the
parenthesised form is not usable here: MySQL records the *client connection's*
character set into it. A column declared `DEFAULT ('x')` reads back from
`information_schema` as `_cp850'x'` over one connection and `_utf8mb4'x'` over
another. The differ would compare that against the model's `'x'`, see a
difference, and propose the same change on every run forever -- phantom drift
that also changes shape depending on how the connection was made.

So the model refuses it outright on MySQL: give the column a `max_length` so
it renders as `VARCHAR(n)`, or set the value on insert.

MariaDB accepts a plain literal from 10.2.1 and returns it unchanged, so it is
allowed there -- checked against the live server, since it is genuinely a
version question on that engine and only that engine.

### MySQL reports a default's value, MariaDB the SQL it was written as

`DEFAULT 'new'` on a `VARCHAR` column reads back from `information_schema` as
`new` on MySQL and as `'new'` on MariaDB. SQLite, which keeps the text of the
statement, agrees with MariaDB. Left as reported, a model declaring the default
it wanted matched two of the three engines and drifted for ever on the third --
the same `MODIFY` proposed on every run -- and the bare text could not be told
from an expression such as `uuid()`, which MySQL reports the same way.

`EXTRA` is what separates them: MySQL marks an expression default
`DEFAULT_GENERATED` and a literal not at all. So the reader quotes what MySQL
reports for a literal on any column whose type is not a number, doubling a
quote or a backslash inside it exactly as MariaDB reports one. The three
engines then describe one schema rather than three, and a default that is a
literal can be recognised as one -- which is what lets the scaffolder start a
member off holding it.

### Migrations are atomic on SQLite and resumable on the MySQL family

The same call means two different things, because DDL inside a transaction is
something only SQLite has.

On SQLite the whole run is one transaction. A failure anywhere undoes every
trace of it, the history row included, and the next run starts from nothing.

On MySQL and MariaDB every DDL statement causes an implicit commit, so a
transaction around them would be a lie. Progress is recorded after each
statement and a failed migration resumes from the statement after the last one
*recorded* -- which trails the last one *executed* by one, because a statement
and the record of it are two round trips. A process killed in between will run
that statement again. This is why MySQL-family migration statements have to be
written so that running one twice is harmless; there is no way to close the
window from the client side.

Except where nothing commits implicitly. A migration whose every statement is a
data statement -- classified by leading keyword, as the driver classifies a
failed statement's effect on its transaction -- runs on the MySQL family inside
one transaction, with the UPDATE recording it complete as its last statement.
Rows and record commit together or not at all, so a seed that fails partway
leaves none of its rows, and the kill window above does not exist for it. The
history row is inserted before that transaction, in autocommit, so a failed
seed still shows as started with the progress an earlier release may have
recorded for it, and resumes from there. The classification errs one way only:
a word it does not know keeps the migration on the per-statement path, which is
always correct and merely less atomic.

### An index's collation is carried; an index no model can declare is skipped

D12 covers a *column's* collation. An index can carry one of its own --
`CREATE INDEX ix ON t(name COLLATE NOCASE DESC)` -- and `pragma_index_list`
reports nothing about it: a name, uniqueness and origin. So an index like that
matched the model exactly and was then quietly reduced to
`CREATE INDEX ix ON t("name")` by the first table rebuild, which regenerates
indexes from the model. `pragma_index_xinfo` does report both, and a rebuild
now puts them back for an index that is otherwise exactly the model's.

Carried, not compared -- except on a unique index. There the collation is part
of the rule: `UNIQUE (name COLLATE BINARY)` over a `NOCASE` column admits `Map`
beside `map`, which the model's index refuses. A unique index is the model's
only when its columns compare the way the columns themselves do, and one under
another collation is drift, destructive because the rows it let in may not fit
the index that replaces it. On an ordinary index the collation decides only
which queries it can serve.

What no model can express is the rest of the index: one over an expression,
one with a `WHERE` covering some of the rows, one over a generated column, and
on the MySQL family a functional index or one over a column prefix. Reported
as ordinary indexes, each of those read as an index the model had dropped --
destructive, on every run, taking every other change to that table down with
it. They are left out of the diff instead: never proposed for dropping, never
counted as drift. A SQLite rebuild would still lose one, so it refuses and
names it.

An index like that is still better written as a migration and left out of the
model, where nothing regenerates it.

### A SQLite key generates values with or without AUTOINCREMENT

`INTEGER PRIMARY KEY` on a rowid table *is* the rowid, and SQLite fills it in
on any insert that leaves it out. `AUTOINCREMENT` adds exactly one promise to
that: a value is never handed out twice, even after the row holding the
highest one is deleted.

So such a column reads as an identity either way. Reading it off the keyword
alone meant a scaffolded model sent the key as 0, the row was stored under 0,
and the next insert was refused as a duplicate. The differ does not propose a
rebuild to add or remove the keyword -- the never-reuse promise is not
compared, because rebuilding a table over it would be a destructive operation
to change a guarantee about deleted rows. `.identity()` on a table Schemata
creates still emits `AUTOINCREMENT`, and the high-water mark still survives a
rebuild.

### A SQLite key is NOT NULL only where the table says so

A `PRIMARY KEY` on a rowid table does not imply `NOT NULL` -- a bug SQLite kept
for compatibility -- so `name TEXT PRIMARY KEY` stores a NULL key, and two of
them. The servers force a key to NOT NULL whatever the DDL says; SQLite forces
it only for the rowid alias, which replaces a NULL with a new rowid, and for a
`WITHOUT ROWID` table. Everywhere else the table's own `NOT NULL` is what
decides, and the reader reports what the table enforces.

A model key is always NOT NULL, so a hand-written table keyed that way is
drift: a rebuild, destructive because a NULL key already there would fail it.
The scaffolder writes such a key as a plain member, not an optional, and says
in the generated comment that `verify_schema()` will report the table until it
is rebuilt.

### A STRICT table declares storage classes

`e.strict()` makes a SQLite table `STRICT`: every value is held to its
column's type, from every writer, where an ordinary table keeps 'abc' in an
INTEGER column as text. The servers already hold a column to its type, so
there it changes nothing.

A `STRICT` column may be declared only INT, INTEGER, REAL, TEXT, BLOB or ANY.
So a `STRICT` table spells a bounded string and a fixed one TEXT, a decimal
REAL -- the double it is bound as, whose precision `validate()` has already
held to what a double carries -- and a date or a timestamp TEXT, as SQLite
always does. Nothing SQLite enforced is lost: it never held a string to its
length or a decimal to its digits. What is lost is the declaration. A `STRICT`
table scaffolds its storage rather than its intent -- a timestamp column comes
back as text, a decimal as a double -- and the differ reads a `STRICT` table's
REAL as the model's decimal rather than report a difference no DDL could
remove.

Making a table `STRICT` is a rebuild, and destructive: a row already holding a
value of the wrong type fails the copy, and the run rolls back whole. A model
that says nothing about `STRICT` says nothing against it. The table is left
`STRICT`, a column added to it is spelled the way it accepts, and only a
rebuild for some other reason would lose it -- which that rebuild names.

`STRICT` arrived in SQLite 3.37. Below it, `ensure_schema()` and
`verify_schema()` both refuse a model declaring a `STRICT` table, and name the
tables.

The library's own two tables -- `__schemata_meta` and the migration history --
are `STRICT` on any database new enough for it, because they are held to what
this library asks of anyone else's. Both are created with `CREATE TABLE IF NOT
EXISTS`, so one an earlier release wrote stays as it is: its values were
written by this library either way.

### A view is never broken to make a schema change

SQLite refuses `ALTER TABLE ... DROP COLUMN` when a view names the column --
and a table rebuild runs with `legacy_alter_table` on, which switches that
check off, so the same drop went through whenever anything else about the
table needed a rebuild, and left the view failing on every read.

Schemata checks before either path and refuses, naming the view and the
column. `allow_destructive` does not lift it: that option says yes to losing
rows, not to leaving the rest of the database broken for every other reader.
The check is name-based and deliberately blunt -- a view that mentions both
names anywhere stops the change -- because deciding it properly means
resolving names through every join the view contains. Drop or change the view
first.

### A table's default collation is modelled once, for the whole model

Every table Schemata creates declares `DEFAULT CHARSET=utf8mb4`, and a table
that names its character set takes that set's own default collation, never
the database's: `utf8mb4_0900_ai_ci` on MySQL 8, `utf8mb4_uca1400_ai_ci` on
recent MariaDB, `utf8mb4_general_ci` on older ones. Left there, the same model
sorts text differently depending on which server built the table.

`Model::default_collation()` says it once for every table. It is a
table-level setting and is diffed as one: a table under another default is
drift, healed by `ALTER TABLE ... COLLATE=`, which moves the default a new
column takes and touches no column or row already there.

That alone left the columns behind. The server records a collation on every
text column, so a table built under one default and moved to the model's
keeps its old columns under the old one, while a fresh build of the same
model gives them the new -- and the two recorded the same fingerprint. So a
text column that declares no collation follows the model's default and is
compared with it, as a declared one is with its own: one under another is
drift, moved by the `MODIFY COLUMN ... COLLATE` a declared change is moved by,
with the severity a declared change has. Within one character set that is
additive: re-collating changes no stored value, and what it can break -- a
unique index that finds two rows equal under the new collation, or a key whose
child rows no longer find their parents -- is asked of the table first (see
"Asking the rows"), so a default `ensure_schema()` makes it where nothing
collides. A move to another character set re-encodes every value and stays
destructive. A new
table's columns and a new column still name no collation and take the table's
default as they are created, so nothing new is spelled differently. A column's
own collation stays per column, with `.collation()`. A model that gives no
default leaves every table's and every column's alone, as before.

The two ends of a text key have to compare text alike, or the server refuses
the key (3780). So `Model::validate()` refuses a key whose two columns the
model collates differently -- each its own collation, or the default where it
names none, resolved as the differ resolves it -- and a key into another
schema is held to the same rule against `SchemaBinding::model`, where the
caller passes one. A column the model leaves to its table's default is the
server's to judge.

A key into another schema also bounds what one run can do. MySQL moves neither
end of a text key alone, and a run moves the columns of its own schema only.
Left to itself the referencing schema's run lifted the key, moved its column
and failed putting the key back, leaving it dropped; the referenced schema's
run was refused as any change under an inbound key is. Both are now refused
before anything is sent, naming the key, both columns, both collations and the
order that works: take the key off by hand (`ALTER TABLE ... DROP FOREIGN
KEY`), ensure the referenced schema, then the referencing one, which moves its
column and adds the key back. One schema per run is the limitation; moving both
ends of a key together would mean one run changing two schemas. The index
InnoDB made for the key outlives the `DROP FOREIGN KEY`, under the key's name;
it is not reported as an index nobody declared, since the key rests on it
again once it is back -- unless an index the model declares leads with the
key's columns, where a fresh build has no such index and one standing there is
redundant, however it came to be named.

The scaffolder follows the same line. A column that merely inherits its
table's default is not making a claim and is scaffolded silently; a column
that deviates from it was chosen on purpose and keeps its collation. On a
real 114-table schema that is seven columns out of 279 text ones.

### When a statement ends the transaction, which way it went

Neither engine announces that a transaction has ended. The connection finds
out by asking after each statement -- the MySQL family's status flags,
SQLite's autocommit -- and the answer is only that it is gone. Which way it
went is what the caller needs: a rollback is theirs to retry, a commit is not.
So it is read from the statement that was running when it went.

Nothing in a SELECT or a DML statement can commit. A transaction that ends
under one was rolled back by the engine -- a deadlock, a lock-wait timeout
under `innodb_rollback_on_timeout`, MariaDB's snapshot-isolation write
conflict (1020), or a rollback already under way for some other reason -- and
is reported as rolled back, which a retry loop can act on.

DDL on MySQL and MariaDB commits implicitly *before* it runs, so the work in
front of it is committed whether the DDL itself then succeeded or not.

A `CALL` is the case where the outcome genuinely cannot be told. What the
procedure did to the transaction -- committed it, rolled it back, or started
another -- is not visible to the client, so that is recorded as unknown and
left to the caller to resolve with `ChangeTracker::commit_within()` or
`rollback_within()`. SQLite's `execute()` is treated the same way, because it
takes a script and the statements before the failing one have already run.

This used to be decided from the error code alone: 1213 and 1205 were a
rollback, and everything else was taken for DDL's implicit commit. Every other
way a transaction can be rolled back therefore came back to the caller as work
that might have been committed -- the one answer no retry can be written
against.

### A procedure that ends the transaction is outside what the library can see

Raw SQL that would end or restart the caller's transaction is refused unsent
while one is open -- `COMMIT`, `ROLLBACK`, `BEGIN`, `START TRANSACTION`, `END`,
`XA`, a `SET` of the session's `autocommit` -- because everything that watches
a transaction here (the connection's count, the change tracker, the RAII
guard) would go on describing one the server no longer has.

`CALL` is not refused, and cannot be covered. A procedure that runs `COMMIT;
START TRANSACTION` and writes again leaves the session in exactly the state it
was in before, and no client-side question distinguishes the two:

- `session_track_transaction_info` reports the state the transaction is now
  in, not what it has been through, so a restart looks like no change at all.
- `information_schema.innodb_trx` carries a transaction id that would change,
  but reading it needs the `PROCESS` privilege, which an application account
  is not given.
- GTID tracking would show the committed transaction, and needs `gtid_mode`
  on, which is a server-wide setting and off by default.

None of those is both reliable and privilege-free, so none is used. Where the
procedure ends the transaction and something afterwards notices, the outcome
is reported as unknown and left to the caller; where it commits and opens
another, nothing notices. A procedure that manages transactions is the
caller's to call outside one.

### What a pooled connection sheds, and what SQLite keeps

A connection returned to the pool is rolled back and then reset, so the next
borrower starts from what the factory opened rather than from what the last
borrower left behind.

On MySQL and MariaDB the reset is `mysql_reset_connection`: one round trip, no
privilege, no re-authentication, and it clears temporary tables, user
variables, prepared statements, table locks, `GET_LOCK()` locks and session
variables. `autocommit` is the one that matters most -- a session left at
`autocommit = 0` turns the next borrower's ordinary writes into a transaction
nobody commits, and the borrower after that rolls them back. The character set
is applied again afterwards, because it is negotiated during the handshake
rather than set by a statement, so the reset drops it. So are
`MySqlOptions::init_statements`: a setting the application opened every
session with -- a `lock_wait_timeout`, a `time_zone` -- is a session variable,
and the reset would otherwise hand the next borrower the server's default in
its place.

There is no automatic reconnect. The client libraries' own
(`MYSQL_OPT_RECONNECT`, deprecated in MySQL 8.0.34) replaces a lost session
with a new one in the middle of whatever was running, and the statement that
noticed is retried in a session with no transaction, no temporary tables and
none of the settings above -- silently. A lost connection is reported as a
`connection_error` instead, and the pool's ping on checkout is where a dead one
is replaced, through the factory and so through the same options.

The rollback goes first for the same reason: a session at `autocommit = 0` has
a transaction open whether or not anybody said `BEGIN`, and it has to be ended
while that setting still stands.

SQLite has no session, and no server to ask. The driver puts back what it set
itself -- the busy timeout and `foreign_keys` -- and that is the whole of the
promise there. A `PRAGMA` a borrower changed (`journal_mode`, `synchronous`,
`case_sensitive_like`, `recursive_triggers`), a database it `ATTACH`ed, and a
`TEMP` table it created all stay on the handle, because nothing can enumerate
what was changed in order to undo it. Code that changes those on a pooled
connection has to change them back.

### `take()` and `skip()` do not apply to `remove()`

MySQL accepts `DELETE ... ORDER BY ... LIMIT n`; a stock SQLite build does
not, since that needs `SQLITE_ENABLE_UPDATE_DELETE_LIMIT` at compile time.
Rather than have the same call delete ten rows on one engine and all of them
on the other, a delete carrying a limit is refused outright.

### A changed default lands with the next unrelated rewrite

Column defaults are not compared: the engines rewrite them on the way in, and
a literal comparison reports drift on a database that matches. So nothing
ever proposes changing one. But everything that rewrites a column writes the
model's default back with it, and the engines rewrite at different times.
Every MySQL-family `MODIFY` -- lengthening the column, making it nullable --
carries the model's current default, and every SQLite rebuild regenerates
`CREATE TABLE` from the model, defaults and all. A default changed in the
model therefore lands on MySQL and MariaDB the next time that column is
altered for some other reason, and on SQLite the next time anything about the
table needs a rebuild, which may be a different column altogether. Until
then each engine keeps the old one, and `verify_schema()` says nothing either
way.

Change a default with a migration, alongside the model: on the MySQL family
`ALTER TABLE orders ALTER COLUMN status SET DEFAULT 'open'`. SQLite has no
statement that changes a default in place, so there the migration is a table
rebuild of its own, or the new default is left to arrive with the next one.

### A column's place: in place on the servers, last on SQLite

The model's declaration order is the order wanted. A new column goes in at
its place: `ADD COLUMN ... AFTER` the model column before it, or `FIRST`.
Both servers do that without copying the table. MySQL 8.4 does it at
`ALGORITHM=INSTANT` wherever it adds a column instantly at all. MariaDB 12.3
does the same, except on a table holding a generated column, which it copies
to take a column anywhere but last. There the column goes last. SQLite has no
position at all, and a new column always goes last.

Moving a column already there is different on each engine. MariaDB does it in
place (`MODIFY COLUMN ... AFTER`, `ALGORITHM=INSTANT`), except past a virtual
column. MySQL 8.4 rebuilds the table for any move (`INPLACE` at best), and
SQLite rebuilds the table too. So the differ moves columns unasked only on
MariaDB, and asks for `INSTANT`, so that the server refuses rather than copy.
A refusal (1845, 1846) leaves the move as a notice and fails nothing. On MySQL
and SQLite the move takes `DiffOptions::reorder_columns`.

A column's place is never drift. It is reported in `SchemaDiff::notices`, and
`verify_schema()` passes, because a database grown by an earlier release, with
its later columns last, is not wrong, only differently ordered. The order to
reach is computed from the table as it will be once the run's own columns are
added. The longest run of columns already in model order stays put, and each
other column goes after its model predecessor, in model order: the fewest
moves, in one statement per table. A live column the model does not declare,
such as a generated one, keeps its place relative to the rest.

### MySQL on Windows keeps a table name as a file name

InnoDB stores a table in a file named after it, and writes a character
outside ASCII into that name as an escape several characters long. On Windows
the path to that file has a limit, so a table name of 64 accented letters --
64 characters, within every identifier rule -- is refused by MySQL there with
"path length too long for table" (3913), while MariaDB and SQLite take it.
`validate()` cannot refuse it, because the limit depends on the host and on
where its data directory sits rather than on the name. A model that has to
deploy to MySQL on Windows is safest with short or ASCII table names.

### -0.0 keeps its sign only on MySQL

Written to a `double` column, -0.0 reads back as -0.0 on MySQL and as 0.0 on
SQLite and MariaDB. SQLite writes a REAL with no fractional part to disk as an
integer, which has no negative zero, and MariaDB hands back an unsigned zero as
well. The two compare equal on every engine and in C++, so only code that asks
`std::signbit` can tell them apart. No reader can restore a sign the engine did
not keep, and refusing -0.0 on the way in would refuse a value every engine
stores as zero without complaint, so it is left as the engines have it.

### Invalid UTF-8 in text is stored only by SQLite

SQLite keeps the bytes of a `std::string` as they are, valid UTF-8 or not, and
hands them back unchanged. MySQL and MariaDB check text against the column's
`utf8mb4` character set and refuse a malformed sequence with error 1366,
"Incorrect string value". The same write therefore succeeds on one engine and
raises `query_error` on the other two.

Not guarded, though identifiers are. An identifier is syntax and is checked
once, when the model is; a value is data, a check would scan every string
written, and bytes that are not UTF-8 have no one right reading to convert
them to. Text that may not be UTF-8 belongs in a `schemata::Blob`, which every
engine stores as given.

### A key into another schema exists only on MySQL

`references()` with a schema alias declares a key onto a table in another
schema on the same server, and only MySQL gets one: `validate()` refuses it for
SQLite, which can name a table in an attached database only unqualified and
enforces no key across two files, and for MariaDB, whose keys across databases
the reader does not yet compare.

The alias is the model's and the schema's name is the environment's. The model
says `world`; `DiffOptions::schema_bindings` says, for this run, that `world`
is `hb_dev_world`. So the fingerprint hashes the alias and one model hashes
alike in every environment of an engine, while the binding is recorded beside
the fingerprint in `__schemata_meta`, so that a database whose keys were made
against one schema is not trusted when bound to another. The differ binds the
aliases to names before it compares anything (D4), and from there on sees only
what the server sees.

Two things follow from the other schema not being this one's. It has to exist
before a key can reference it, so schemas are ensured in the order their keys
run, and a call made out of order says which schema to ensure first. And a key
another schema holds is not this schema's to drop: a change the server refuses
while that key stands is refused before anything runs, naming the key,
whatever `allow_destructive` says.

### An upsert keys on any unique key on the MySQL family

SQLite's `ON CONFLICT (k) DO UPDATE` names the key it keys on, and a row that
collides on some other unique key raises `unique_violation`. MySQL's and
MariaDB's `ON DUPLICATE KEY UPDATE` names none: it fires on a collision with
any unique key of the table, and overwrites the row it collided with there. No
spelling of the statement narrows it. So `upsert_many()` and `upsert_rows()`
check, before anything is sent, that the key named is the primary key or a
unique index -- as the model has the table, or as `SHOW INDEX` reports one the
model does not hold -- because keying on anything else would be keyed
on something other than what the call says. What the check cannot stop is the
case it is documented for: keyed on the id, a row whose unique email collides
with another row's overwrites that row on the servers and fails on SQLite.

The keys `SHOW INDEX` reports are kept on the connection, by target schema
and table, and forgotten where its statement cache is emptied, since they go
stale by the same rules: a `USE` moves the session's default schema, DDL
through the connection may add or drop a key, a session reset drops a
temporary table. A caller upserting every few milliseconds pays one `SHOW
INDEX` per connection and table rather than one per call; DDL from elsewhere
waits for `clear_statement_cache()`, as a renamed column does. The target
schemas a write found are kept beside them but are the server's, not the
session's, so a session reset keeps them: a pooled caller with
`reset_session_on_return = true` pays one `SHOW INDEX` per lease for a table
the model does not hold, and no schema lookup after the connection's first. A
schema dropped since is forgotten, and refused by name, when a write finds it
gone.

A write into another schema than the session's names the schema in each
statement rather than switching to it. The schema calls switch -- everything
they read and write is relative to the session's schema -- but a bulk write
is one table, qualifying it is complete, and a `USE` would empty the
statement cache that the write's statements are kept in.

The two count differently too: SQLite one for each row inserted or
overwritten, the servers two for an overwrite and none for a row sent with the
values it already had -- one, under `MySqlOptions::found_rows`.

A multi-row statement's text is its shape: the table, the columns, the kind of
write and the number of rows. With the statement cache on, a call repeated in
one shape -- the pilot writes a row at a time in one place and exactly a
hundred rows a call in another -- is one Execute a statement after its first
call, or after its second in a cache already full, where a statement short of
a full one used to be prepared and closed every time. The row count being
part of the text is also the hazard: a caller whose count varies sends a new
text every call, and an LRU cache given all of them
would hand its capacity to statements nobody runs twice. A count is not
enough of a bound: sixteen statements nobody runs twice still push sixteen
queries out of a cache that was full of queries. What tells a shape worth a
place from one that is not is whether it comes back, so that is the rule.
With a place free in the cache a short statement is kept at once, since it
costs nobody anything. With the cache full, one the connection has not sent
before is prepared and closed on its own, as in rc.14, and remembered; sent a
second time, it is kept as any statement is, and the cache's least recently
used goes for it. Around that there are still never more than sixteen, nor
more than half the cache (none in a cache of one, where one would only take
turns with the caller's statement) -- past that, one that is kept takes the
place of the least recently sent other, so a shape in use is never the one
closed -- and none binds more than 4,096 parameters, since a count of
sixteen says nothing about sixteen statements of 60,000 parameters each.
Full statements are not counted: a call has one text for them whatever its
size.

Sixteen is the default and not the rule: the number is
`StatementCacheOptions::max_partial_bulk_statements`, set with the rest of
the cache's options on a connection or through a pool's (SCH-0028). The
pilot's saves send every row count from 2 to 100, ninety-nine shapes that
all repeat, and at sixteen five calls in six prepared and closed a statement:
4.66 commands a call, measured, where a statement prepared by hand takes
3.00. At 128 in a cache of 256 it is 3.00. Sixteen stays the default because
a cache is sized for its caller's queries, and a caller who set nothing
should not find more of it than that given to a write's row counts. Half the
cache bounds it whatever is asked, and 4,096 parameters each one; zero keeps
none, and leaves the full statements kept. It is read at each write and not
when it is set, so a change on a live connection holds from the next one:
lowered, the least recently sent beyond it are closed then.

So a caller whose row count never repeats takes no statement's place in a
full cache at all, and a shape that repeats costs a full cache one Prepare
more than an empty one. What the connection remembers is the hash of each
short statement it sent and did not keep, the last 64 of them: eight bytes
each, so the memory is bounded whatever the statements' size, and 64 because
the pilot's save is 47 calls -- a shape sent once a save is still remembered
at the next, however many other shapes the save sent between. Two texts of
one hash are both taken for seen, which keeps one a call early and costs
nothing else. The list is emptied with the cache.

The 64 is a floor. Where more than 32 may be kept the connection remembers
twice as many as that: ninety-nine shapes sent in turn through a full cache
each come back after ninety-eight others, a list of 64 has forgotten every
one of them by then, and none would ever be kept. Twice the bound, because a
caller whose shapes fit the bound sends fewer than that between two sendings
of one.

None of that helps a caller whose row count has no reason to repeat
(SCH-0030): the pilot's checkpoint writes the rows that changed, 30 to 50 of
79, and its acceptance is every count from 1 to 200. Keeping a statement a
count is not the answer, though it meets the test: a prepared multi-row
statement costs MySQL 8.4 about 8 KiB a row of eleven columns -- 0.9 MiB for
a hundred rows -- and one for every count to 200 came to 157 MiB a
connection (measured). So where the rule above would prepare a statement and
close it -- the bound reached, or zero; a first sending in a full cache; one
past 4,096 parameters -- the rows are sent as chunks instead: 16 rows times
a power of two, largest first and none past 4,096 parameters, then what is
left under 16 as one statement. Two hundred rows are 128, 64 and 8. Each
size is one text whatever the call, so it is kept like a full statement and
not counted against the bound; eleven columns have 20 of them, about 5 MiB
on the server, and no shape more than 24. The cost is in round trips: 2.45
Executes a call for 1 to 200 rows at the default bound and 1.21 for 30 to
50, and the transaction or savepoint a call of several statements takes --
4.07 commands a call where a statement kept by hand is 1.00, and 15 to 25%
more time on loopback, a third of it the server's own per statement
(measured).

What is kept under its own row count is unchanged up to the bound, so a
caller whose count repeats is one Execute from its first call as before.
At the bound the ones kept stay against a count that merely comes by:
letting a new count take the least recently sent one's place, as rc.15 did,
is what made a varying caller prepare on every call. But first come cannot
be the whole rule either. Fifteen counts sent once and then a hundred rows
a thousand times left the hundred rows as chunks for ever, five commands a
call where they had been one (found in review, measured); on the pilot's
connection the checkpoint's 21 counts could take the places its 47
hundred-row saves need. So the places go to the counts sent most. The
connection remembers the row counts of its last 64 statements cut short,
and a count not kept that is 16 of them, and twice what the least sent of
the kept ones is besides, takes that one's place: a count that dominates
is kept by its sixteenth call or its eighteenth, and one that stopped
coming is the first to go. A window and not a decayed counter, because it
forgets exactly -- nothing of a burst is left 64 statements later -- and
64 hashes are half a kilobyte. The margin is for the counts that take
turns: 21 drawn at random are three of the 64 each, give or take, and
200 are one or none, so none reaches 16 and nothing is prepared once the
chunks are (a thousand random calls of each, counted on the wire). With a
margin of four in place of sixteen they displace one another all day.
Counts idle past `max_idle` still leave with the cache's own eviction.

The chunks are for the MySQL family, where the cache has room for them:
SQLite prepares in the process and gains nothing. With the cache off
nothing is kept, so nothing is composed. And they are for as many shapes as
the cache can hold the chunks of. A shape's chunk statements are up to 24,
and four tables written at varying counts through a cache of 32 that
composed them all prepared on 731 calls of 800 -- worse than rc.15, with
the extra Executes on top (found in review, measured). So a connection
composes one shape for every 24 places the cache has beside the row counts
it may keep: none under a cache of 40 at the default bound of 16, one from
40, two at 64, four at 128, ten at 256. The room is not made by keeping
fewer row counts. That was tried -- eight kept in a cache of 32, to leave
the 24 -- and twelve row counts taking turns went from one command a call
to 2.16 (found in review, measured): the ones cut off never earn a place
back, taking turns. A cache without the room is left rc.15's rule whole.
A shape past the ones composed takes that rule too, and takes a composed
shape's place once that one has gone 256 statements cut short without
being composed -- by count, like everything else here, so that it does not
depend on a clock. In the tests four such tables in a cache of 40 and of
64 prepare no more than in a cache of 39, and the shapes composed prepare
nothing; and twelve and sixteen row counts in turn are one Execute a call
in caches of 32 and 36.

One thing the rule gives up. A row count that repeats, arrives after the
bound is full, and is under a quarter of the connection's statements cut
short does not reach the sixteen in sixty-four, and stays chunks -- about
five commands a call where rc.15's least-recently-sent rule had it at one,
though the connection as a whole sends no Prepare where it sent some four
hundred in a thousand calls (found in review, measured). The bound is the
remedy: `max_partial_bulk_statements` raised to the row counts that repeat.

What else was measured and left (1,000 upserts of 1 to 200 rows, eleven
columns, Release, MySQL 8.4 on loopback): the eight powers of two alone,
2.3 MiB and 5.57 commands a call; a multiple of 16 and one of 1 to 15, 3.60
commands but 27 statements, 11.5 MiB to 200 rows and about 34 at the cut;
padding an upsert to a fixed size with repeats of its last row, which is
one command and leaves the affected count alone, but fires the table's
triggers for each repeat, adds one a repeat under `found_rows`, and cannot
be done to an insert; one statement over `JSON_TABLE(?)`, which needs
`ERROR ON ERROR` on every column not to write NULL for a value of the wrong
type, base64 for binary and a string for a DECIMAL, and was no faster; the
values written into the SQL text, which moves escaping into the library;
and a one-row statement run once a row, a hundred commands a call and ten
times the time. Oracle's client library has no array binding; MariaDB's has,
for MariaDB servers.

Two rules were tried before this one. The first never let a short statement
take another statement's place, and a connection whose cache filled up
before its first repeated bulk call kept none of that call's statements
however often it ran. The second let the first two on a connection in
unconditionally: enough for two repeating shapes, but three evicted one
another on every call while cold statements kept their places, and a shape
pushed out after the two were spent was prepared on every call until the
cache was next emptied. Keeping only shapes seen twice everywhere, free
place or not, would make the second call of every shape a Prepare for
nothing; keeping only short statements under some row count rests on a
number no caller's batch size has a reason to fall under.

On the MySQL family, with the statement cache on, a call with no
`max_rows_per_statement` is cut to statements of 4,096 parameters. One
statement for the whole call -- 65,535 parameters allow 5,957 rows of eleven
columns -- is the fewest round trips, but its text belongs to that row count
alone, and the server's cost of preparing it grows with its parameters: 4,684
rows of eleven columns took about two thirds longer in one statement prepared
for the call than cut into statements already prepared (measured, Release,
MySQL 8.4 on loopback: about 230 to 250 ms against 115 to 145). Cut, every
call shares its full statements whatever its size and prepares at most the
last. That is a gain only where the statements are kept. With the cache off,
which is the default, each of the thirteen would be prepared and closed --
41 commands where one statement is 3, for the same time -- so there the call
is cut as it always was, and a caller who sets nothing sees no more
statements than before. A call that is cut is several statements in a
transaction of the call's own or under its savepoint, which is what a call
past the parameter limit always was. SQLite prepares in the process and is
left at its parameter limit. `max_rows_per_statement` set to anything is
honoured up to the parameter limit, so setting it at or past that limit is
the way back to one statement. Within a call the full statement is held
across the statements that run it, so a cache-off caller with a cap of its
own prepares it once a call rather than once a statement.

A call of several statements needs a transaction around it, and whether one
is open is not only the connection's count to say. The count knows
`begin()`; it does not know a `START TRANSACTION` sent as raw SQL, or the
standing transaction of a session at `autocommit = 0`. Beginning one on top
of either is the wrong thing on every engine: MySQL and MariaDB commit what
was pending, and the call's own COMMIT then commits its rows past any
ROLLBACK the caller sends later; SQLite refuses the BEGIN. So before it
begins, the call asks what the server last said (the status flags of the
last packet on the MySQL family, the autocommit flag on SQLite: no round
trip, but for one straight after an error), and where a transaction is open
it joins it under its savepoint, as
it joins the caller's own, and commits nothing. Two things the flags do not
show. `LOCK TABLES` is not a transaction, and the call's `START TRANSACTION`
releases the locks as the server does for any -- a caller keeps them by
setting `autocommit = 0` before taking them, which a call of several
statements was measured to leave held; and a session at `autocommit
= 0` with nothing pending has no transaction until a statement starts one,
so the call begins and commits its own and its rows are committed. Both are
documented rather than worked around: the first cannot be seen from the
client, and the second would take reading `@@autocommit`, a round trip a
call, for a mode `MySqlOptions::init_statements` already refuses to set.

`max_allowed_packet` is read once per session and kept on the connection. Its
session value is read only -- the server refuses `SET SESSION
max_allowed_packet`, and `SET GLOBAL` reaches only sessions started afterwards
-- so nothing sent through a connection changes what it read, and reading it
on every call was a round trip for an answer that could not differ. It is not
forgotten where the statement cache is emptied, since a `USE` or DDL cannot
move it; it is forgotten by `reset_session()`, because the server's reset
starts the session's variables again from the globals as they are by then,
and a connection opened to replace a dead one reads its own.

A multi-row write runs as one transaction, or under a savepoint inside the
caller's, because a call cut into several statements would otherwise leave the
statements before a failure applied: every engine rolls back the statement
that failed and nothing before it. That holds on a table that keeps
transactions -- InnoDB, and SQLite's. On MyISAM, MEMORY and the MySQL family's
other non-transactional engines, `BEGIN`, `ROLLBACK` and savepoints undo
nothing, so the rows written before a failure stay, those the failing
statement wrote ahead of it included. The savepoint's name is
`schemata_bulk_` and a number of the call's own, because MySQL replaces a
savepoint of the same name: a fixed one would take the caller's.

An upsert keyed on a generated key sends NULL for an entity that holds the
zero of one never saved, so each such row gets a key of the engine's. Sent as
0, the new rows of one call would all be the row with key 0 on SQLite, and on
the servers under `NO_AUTO_VALUE_ON_ZERO`.

No multi-row write reads a generated key back. MySQL reports the first id of a
multi-row insert, SQLite the last, and under InnoDB's default
`innodb_autoinc_lock_mode` = 2 the ids of one statement need not be
consecutive, so which row got which cannot be told from either. The tracker's
one-row inserts are the path for a caller who needs the keys.

### An UPDATE by name counts the rows it matched, on every engine

`update_rows()` returns the rows its filter matched, whether or not the
assignment changed them. SQLite counts that way itself: `sqlite3_changes()`
counts every row an UPDATE's WHERE finds. The MySQL family's affected rows are
the rows *changed* -- a row already holding the values is not one -- unless the
connection was opened with `MySqlOptions::found_rows`, and a caller asking
"did my row exist?" would read 0 for a row that is there. So the servers are
asked what they matched, and not what they changed: the info line an UPDATE's
OK packet carries (`Rows matched: 1  Changed: 0  Warnings: 0`), read with
`mysql_info()` once the statement has run, prepared or not, and kept as
`Connection::matched_rows()` beside `affected_rows()`. Its first number is
taken; a line without one, or none, falls back to the affected rows. Only an
UPDATE is read this way (`driver::is_update()`): a multi-row INSERT has an info
line too, whose first number is the rows it was sent.

`delete_rows()` returns the rows deleted from its own table. Rows a foreign
key's `ON DELETE CASCADE` takes from another are counted by neither family:
InnoDB counts the statement's table, and `sqlite3_changes()` leaves out what a
foreign key action or a trigger does.

### A generated key is the engine's own, and read only where there is one

`insert_row()` gives back a key only where the table has a column the engine
fills with one: an AUTO_INCREMENT column on the servers, a rowid alias on
SQLite -- the one primary-key column declared exactly `INTEGER`, in a rowid
table, and not `DESC`. `last_insert_id()` answers something for every table,
which is why it cannot say by itself whether there was a key: `mysql_insert_id()`
is 0 for a table without an AUTO_INCREMENT column, and SQLite's last rowid is a
rowid whether or not anything names it. Which column that is comes from the
model where it holds the table, and otherwise from the table as the engine
describes it -- `SHOW COLUMNS`, which finds the table as a statement does, a
`TEMPORARY` one first; `PRAGMA table_info` and `index_list` on SQLite -- asked
once per connection, table and target schema, and forgotten with the unique
keys `upsert_rows()` reads, by the same rules. A key the caller writes
explicitly is the one given back: it is the row's key, and it is what both
engines report.

### A read by name without a model names its columns, and sorts only when told

`select_rows()` without a model holding the table refuses an empty column list
rather than sending `SELECT *`: that reads whatever the table has today, in its
order, into the positions a caller wrote against the columns it had before --
the positional read `materialise()` is careful never to do. With a model, an
empty list is the model's columns in the model's order.

The default order follows the same line. With a model holding the table it is
the primary key ascending, so a table read in pages sees each row once while
nothing writes. Without one there is no key the library knows of, and no
`ORDER BY` is sent: an order it made up -- the first column, say -- would cost
a sort the caller may not want and promise a stability it cannot keep. The
rows come as the engine reads them, which is documented as no order at all.

### A prefix is escaped with `!`, and `LIKE` compares as its engine does

`where::starts_with()` binds its prefix as a `LIKE` pattern with `!`, `%` and
`_` escaped and a `%` after it, under `ESCAPE '!'`. Not a backslash: the MySQL
family reads one inside a string literal unless `NO_BACKSLASH_ESCAPES` is set,
so `ESCAPE '\\'` would mean two different things by `sql_mode`, and SQLite has
no default escape at all. `!` is a plain character in every string literal on
all three, so the clause reads the same everywhere and a backslash in the prefix
is an ordinary character. The pattern is bound, and a prefix on an indexed
column is read by the MySQL optimiser as a range of the index, as a literal
prefix would be.

What `LIKE` then compares is each engine's own. The servers compare under the
column's collation: a `_ci` one without regard to case, an `_ai` one without
regard to accents, a `_bin` one exactly; unlike `=`, trailing spaces count.
SQLite compares the 26 ASCII letters without regard to case and every other
character exactly, whatever the column's collation, unless `PRAGMA
case_sensitive_like` is on. The library does not paper over that: a case- and
accent-folding prefix match on SQLite would need a function of its own, and on
the servers the collation is the schema's decision, as it is for `=`.

The escaping is byte by byte, and that is exact wherever no byte of a
multi-byte character can be `!` (0x21), `%` (0x25) or `_` (0x5F): in UTF-8,
whose every byte of such a character is 0x80 or above, and in any single-byte
set. SQLite's text is UTF-8, and the MySQL family's connections speak `utf8mb4`
unless `MySqlOptions::charset` names another set. Under sjis, cp932, gbk or big5
the second byte of a character can be 0x5F, and an escape put before it splits
the character; the library does not decode the connection's character set to
avoid that, and says so rather than pretend.

### A filter is n-ary, and a statement is held to the parameters it may bind

`f = f || where::eq(...)` in a loop is the natural way to build a filter over a
list the caller has, and as a binary tree it was a tree as deep as the list:
writing it as SQL, walking it for its columns and freeing it all recursed that
deep, and two hundred thousand terms overflowed the stack. Combining two
filters under one operator therefore merges their operands into one node. The
nodes are immutable and shared, so the merge cannot append to the left node's
list in general -- another filter may have been built from it -- but it can
where the list ends where that node does: each node reads the first
`operand_count` of a list it may share, and appending past that count is
invisible to it. A second filter built from the same node copies its part. So
the loop is linear, and nothing recurses deeper than the operators alternate.

Two limits keep the sharing honest. Nothing that reads the list is appended
to it: an operator node may hold the node whose list it would join --
`a || !a`, `a || (a && z)` -- and a list holding a node that holds the list is
a cycle of `shared_ptr`s that is never freed, so adding one copies instead.
Which operator nodes do is searched for before the append, through every list
they reach however deep, to a bound of 64 lists and 512 of their items past
which the append copies too: a loop adding `(a && b)` or `!a` each time appends
in place and stays linear, where copying every operator node made it
quadratic. The search walks each list whole, not only the part some node
counts: the list owns its tail, and a tail can lead back (`r = n1 || p` appends
`p` to `n1`'s list, and `q = p && !n1` then appends `!n1` to `p`'s). And since
lists grow, two appends each searched before the other could each close the
other's cycle, so the search and the append it allows hold one process-wide
mutex; appending leaves alone adds no path to any list, and takes only the
list's own lock. The search starts from what is added, so a loop's search
stays as small as one turn's operands. And a
node keeps alive whatever later builds appended past its count, for as long
as it lives; that is the price of sharing, and it is bounded where it can be:
a node built over one whose list is more than twice its count takes a copy of
that node holding only its own operands.

A statement binding more parameters than the engine takes is refused as it is
built, with the number and the limit, rather than by the server's error once
sent: an `in()` list is where that happens, and its length is the caller's to
split. Each length of list is also its own statement text, so lists of many
lengths fill the statement cache with one statement per length.

### Migrations from a directory: the file's bytes are the record, and a baseline is new

`migrations_from_directory()` is what a project with its migrations in
`.sql` files wrote for itself -- the pilot's loader was some 240 lines -- and
it decides three things a caller would otherwise decide differently each
time.

What is recorded is a hash of the file's bytes, read in binary, not of the
statements split from it: a migration listed at every start is checked
without being split, and a file too large to hold is read only to run. The
bytes hashed at listing are the bytes run -- `load_statements` reads the file
again, and refuses it where its hash moved, since a file edited between a
deploy's listing and its run is one the history would describe wrongly. The
hash is Schemata's own `Fnv1a` by default, so a project new to files records
what the rest of the library would; `FileHash::fnv1a64` is the standard
FNV-1a 64, because a project arriving with a history its own loader wrote --
the pilot's, with the standard offset basis -- must match what it recorded or
read every migration as edited; and `hash_function` is any other.

The order is the file's number, as a number, and a directory whose numbers
order its files otherwise than their ids sort as text is refused: `migrate()`
orders ids as text, and `999_x` before `1000_y` by number is after it by
text, so the list would run in an order the directory does not say, or be
refused as out of order on a database that ran one of them.

A baseline -- `-- baseline` in the header -- leaves every file before it out
of the list. That is all `migrate()` needs to squash a history: a recorded
migration the list leaves out is not run, not compared and not refused. What
it does not do is skip the baseline on a database that ran the files it
replaced -- the baseline is new there, and it runs. Recording it as run
without running it would need the library to know which recorded ids a
baseline stands for, and a database that ran some of them, or ran them in an
older form, is one where the baseline's content is exactly what is missing. So
a baseline is written to be harmless where what it states is there, as the
pilot's are (`INSERT OR REPLACE` of every row), and the header documents it.
A baseline is also a new file, numbered after every file any database has run:
the ids a database recorded anchor `migrate()`'s order rule whether the list
holds them or not, so one numbered lower is refused as out of order, and an
existing file given the `-- baseline` line has changed, and is refused as
changed.

That a recorded migration the list leaves out is not looked at is also what
hides a deleted file: to `migrate()`, a migration a baseline replaced and one
whose file was removed after it ran are the same thing. Telling them apart
from where the id sorts was considered and dropped. It needs a baseline flag
on `Migration`, it cannot say which of two unlisted ids below a baseline was
replaced and which was deleted, and it makes "the database is ahead of the
code" a third case with a rule of its own. The pilot's rule is simpler and
decides all three: **a superseded file stays on disk**, so a directory is
append-only even after a baseline, and "missing" is a recorded id that no
known file names. Nothing is inferred from order.

So the check is three small things. `list_migration_directory()` returns the
ids of the files before the newest baseline beside the list -- the loader
already listed them and read their headers, and dropped them.
`MigrateOptions::known_ids` takes them, or the ids a hand-squashed list
replaced: the caller vouching for an id is the only way `migrate()`, which
sees a list and never a directory, can know a file is there. And
`MigrateOptions::refuse_missing` refuses a recorded id in neither, as
`MigrationRefusal::missing`, beside the other history checks and before
anything runs. It is off by default because on would refuse every existing
caller of a baseline, who passes no `known_ids`; off, nothing is read that
was not read before. `missing_migrations()` is the same function over the same
rows, returned instead of thrown, so the two cannot disagree; it takes a list
rather than a directory so a caller that builds its list in code has it too,
and returns the history rows rather than ids because the caller holds nothing
else about a migration it no longer has. Ids are compared as bytes, as the
history is keyed: a known id in another case names nothing, and the refusal
says so, where a listed one that never ran is still a `case_twin` first.

The header is the leading block of `--` lines, read as `key: value`, keys
ignoring case. Only `phase`, `baseline` and the caller's note directive are
directives; every other line is a comment, since a header is written for people
first and free text in it must not be refused. A directive given twice is
refused rather than resolved, and `-- baseline: no` is refused rather than read
as a baseline. The `--` of a header line is followed by a space, a tab or the
end of the line on every dialect, because MySQL and MariaDB read `--` as a
comment only so and `split_script()` agrees: `--phase: any` would stay in the
first statement, and the server would answer 1064. Such a line spelling a
directive is refused on every dialect, since a header that works on SQLite and
fails on the servers is the one to catch early; any other such line is a
comment on SQLite and refused on the servers, where it is not one. Both are
refused only in a file from the newest baseline onward: those are the files
handed over, and a file a baseline replaced sends nothing, so a line in it that
no server will read is no reason to refuse the directory. A `--baseline` with
no space in an older file is safe to pass over: a newer file is the baseline,
so that one could not have been the newest. An older file is still refused for
an unknown phase, a directive given twice or a UTF-16 byte order mark: those
are faults in what the file says, not in how one server reads it.

The names are UTF-8 on every platform. `path::string()` on Windows is the ANSI
code page's: it throws for a character outside the page, and for one inside it
gives the page's bytes -- an id that differs from the one a Linux deployment of
the same directory records, and that a `utf8mb4` history column refuses. So the
id, the description, `origin` and every path a message names are taken from
`u8string()`. On POSIX that is the name's bytes, which need be no UTF-8 at
all, so a path that is none is refused, its bytes shown escaped. Nothing is
normalized: the id is the name's bytes, and a name spelled in NFD records
another id than the same name in NFC.

### A schema copy reads one snapshot through the client, and exists only on the servers

`ensure_schema()` copies the schema before a destructive change when asked
(`DiffOptions::backup_schema`, `backup`), and `copy_schema()` makes the same
copy on its own. The obvious copy is the server's own, `CREATE TABLE ... LIKE`
and `INSERT INTO copy.t SELECT * FROM live.t` per table, and it is the one the
pilot ran. Under InnoDB's REPEATABLE READ the `SELECT` half of that statement
is not a consistent read: InnoDB reads the live table with shared next-key
locks, so that the statement means the same replayed from a binary log, and
reads the latest committed rows. Every writer to the table waits for the copy,
and each table is copied as of its own statement -- thirty tables, thirty
moments.

So the copy creates every shell first -- `LIKE` is DDL, and commits -- and then
opens one transaction at REPEATABLE READ, whatever the session's level, takes
its snapshot with a first consistent read, and reads every table from it with
plain `SELECT`s, which take no lock. The rows cross the client and go back in
through the bulk writer of `insert_rows()`, a page of at most 2,000 at a time,
read in primary-key order after the last page's final key; a DECIMAL key is
compared as a DECIMAL, since the server compares one with a string as a double.
One connection does both, because the MySQL family's client stores a result
whole before the first row is stepped to, so the writes can go between reads.
The transaction the rows are written in is the snapshot's own: committing a
page would end the snapshot.

It costs a round trip of every row: on thirty tables and 91,394 rows it took
about 2.1 s on MySQL 8.4 where the server-side copy took 1.5 s, and 0.85 s on
MariaDB 12.3 where that took 0.4 s. What that buys is a copy that is one moment
of the schema, with the live server writing throughout.

A key over a prefix of a column -- any TEXT or BLOB key, or `PRIMARY KEY
(v(6))` -- is read whole: paged by the whole column the keyset is right, but
`ORDER BY` cannot read the prefix index in the column's order, and every page
would sort what is left. MariaDB's UUID, INET4 and INET6 are paged: each orders
by its own rules (a UUID not as its text sorts), and a string bound against one
is converted to the type and compared by the same rules, pinned with a UUID key
of three versions mixed past a page.

`LIKE` is a copy only of a table that holds its own rows, so the engines are an
allowlist -- InnoDB, MyISAM, Aria, MEMORY, ARCHIVE -- checked before anything is
created, and every other engine is refused: RocksDB, TokuDB, S3 and ColumnStore
as well as the ones named here, and an engine the catalog does not name. The
reason was found by trial on MySQL 8.4: `LIKE` of a MERGE table keeps its
`UNION=(source.m1)`, and the copy's INSERT wrote into the live source table.
FEDERATED, CONNECT and SPIDER point at storage elsewhere in the same way, and
BLACKHOLE's copy is silently empty. An engine not tried is not assumed to be
like InnoDB.

The copy's `sql_mode` is `STRICT_ALL_TABLES,ALLOW_INVALID_DATES,
NO_AUTO_VALUE_ON_ZERO,NO_ENGINE_SUBSTITUTION`. Strict, on every engine, so that
a value the copy cannot hold as it was -- text the connection's character set
cannot carry -- fails the copy rather than be truncated into it. The zero-date
flags are left out and invalid dates allowed, so a zero date, a zero month or
day, or a February 31st that an older mode let in is copied as it is: strict
mode refuses those only through `NO_ZERO_DATE` and `NO_ZERO_IN_DATE`, checked
on both servers.

One value strict mode refuses has no spelling it takes: an ENUM's error value,
the '' with index 0 that a non-strict insert stores for a value the ENUM does
not list. Old data holds it, and a strict copy failed every backup of a schema
that did. Tried on MySQL 8.4 and MariaDB 12.3 under the copy's strict mode: ''
fails with 1265, and so do the integer 0, `CAST(0 AS UNSIGNED)` and each of
those bound as a parameter; the text '0' is taken by MySQL alone, and is a
member where the ENUM lists one. So a row holding the error value -- known by
reading each ENUM column a second time as `e + 0 = 0`, an integer on both
servers where MySQL answers `e + 0` as a double -- is written on its own,
strict mode off for that one statement (MySQL's `SET_VAR` hint, MariaDB's
`SET STATEMENT ... FOR`), with the integer 0 bound for each error value: without
strict mode 0 stores index 0 with one 1265 on both servers, where '' is a
member of `ENUM('', 'q')` -- index 1, stored with no warning, so the copy would
have changed the value or, with one other warning in the row, hidden it. The
warnings the statement drew are counted: one 1265 for each error value, and any
more fail the copy, as the value behind them would have strictly. The count is
the C API's `mysql_warning_count()`, as `Connection::warning_count()`, because
MySQL prepares neither `SHOW WARNINGS` nor `SELECT @@warning_count` (1295), and
because the count is whole where `SHOW WARNINGS` lists only `max_error_count`.
A SET's '' is its empty set, a value like any other, and copies strictly. The
rows around one are still written strictly, in order, a page at a time.

What `LIKE` does not carry, the copy does not have: foreign keys -- which also
means the tables can be filled in any order -- triggers, and the AUTO_INCREMENT
counter. MySQL renames the CHECKs it copies. Views, sequences, routines and
events are not base tables and are left out. SQLite has no schemas to copy
between, and its database is a file that the online backup API and `VACUUM
INTO` copy whole and consistently; asked for a copy, it is refused, pointing at
those.

## Settled, for now

### Licence -- none, all rights reserved

Held deliberately rather than left open. While the repository is private
there is nobody to grant rights to, and an unlicensed repository already
means all rights reserved -- so the decision is to say so explicitly rather
than to pick a licence before there is a reason to.

What a later choice has to account for: Schemata ships no vendor sources, but
whoever builds against it links one. Oracle's `libmysqlclient` is GPL with a
FOSS exception and MariaDB Connector/C is LGPL, and which of those a binary
carries constrains how that binary may be distributed. The constraint lands
on the consumer rather than on this repository, which falls out of D6: not
shipping the clients keeps the obligation where the linking decision is
actually made.

## Prior art

| Project | Why it is not this |
|---|---|
| ODB | Requires an out-of-band GCC-plugin compiler pass. GPL + commercial. Dormant. |
| TinyORM | Closest existing match, but depends on QtCore and QtSql. |
| sqlpp11 / sqlpp23 | Excellent SQL DSL, but no relationships, change tracking or migrations, and schema flows DB to code only. |
| sqlite_orm | `sync_schema()` is the self-healing idea already working, but SQLite only, and it will happily drop your columns. |
| Wt::Dbo | Genuinely EF-like, but lives inside the Wt web framework. |
| QxOrm | Qt again. |
| SOCI | Backend abstraction, not an ORM. |
