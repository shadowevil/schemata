# Plan: the query surface

Round 1 and round 2 of hardening closed defects. This plan closes *absences*:
five things the typed query API cannot express at all, which today force a
caller out of the typed layer and into hand-written SQL -- giving up change
tracking, dialect portability and the compile-time column checks in the same
step.

## Why

The current surface is `where` / `order_by` / `include` / `take` / `skip` /
`to_vector` / `first` / `count` / `any` / `remove` / `to_sql`. That is a
complete CRUD vocabulary and nothing more. Five gaps:

1. **Aggregates.** `count()` is the only one. No `sum`, `avg`, `min`, `max`,
   no `GROUP BY`.
2. **Projection.** `to_vector()` always builds whole entities. Two columns out
   of forty still costs forty, over the wire and in construction.
3. **Bulk update.** `remove()` is a set-based `DELETE`; there is no matching
   set-based `UPDATE`. Deactivating 10 000 users means loading 10 000 entities
   and issuing 10 000 statements.
4. **Relationship filters.** Every emitted statement is a single-table
   `SELECT`. A parent cannot be filtered by a child's column, so "users who
   have posted since March" has no expression.
5. **A typed escape hatch.** Dropping to `prepare()` hands back untyped values
   column by column. Nothing maps a result row back into an entity, so leaving
   the typed API means leaving all of it.

## Shape of the answer

Two mechanisms carry gaps 1 and 2, not one each. A **select list** whose items
are either a mapped member or an aggregate over one unifies projection and
aggregation: `select(&Sale::region, sum(&Sale::amount))` is one call into one
code path, and grouped aggregation falls out of it rather than being bolted
beside it.

Gap 4 is closed as a **correlated `EXISTS`** over a navigation the model
already declares, not as a `JOIN`. D3 already decided against joins for
`include()` -- a join repeats every parent once per child and multiplies with
two navigations. The same reasoning holds here, and `EXISTS` additionally
needs no alias scheme, no duplicate collapsing and no change to the
materialiser: the `FROM` clause stays one table. What it buys is exactly the
gap named above. What it does not buy is reading a child's columns in the
parent's result, which `include()` already does in a second statement.

Gap 5 splits by how the SQL was written. Generated SQL keeps its positional
materialisation -- fast, and a column added out of band cannot shift the
mapping. Hand-written SQL maps **by column name**, because a hand-written
`SELECT` will not match declaration order, with a missing mapped column
reported by name rather than read as null.

## The portability rule this plan must not break

`GROUP BY` is where the engines quietly disagree. MySQL and MariaDB run with
`ONLY_FULL_GROUP_BY` and refuse a bare column that is neither grouped nor
aggregated; SQLite accepts it and returns a value from an arbitrary row in the
group. That is the exact shape of failure this library exists to prevent: code
that passes on the developer's SQLite and returns different numbers in
production.

So the select list is validated before any SQL is emitted, on every engine
equally: with a `group_by`, every non-aggregate item must be grouped; with
aggregates and no `group_by`, every item must be an aggregate. The refusal is
a `query_build_error` naming the offending member.

---

## Ordering

Tier 1 is the select list, because tiers 2 and 4 add expression nodes that the
tier 1 emitter tests cover. Tier 5 is integration and documentation.

---

## Tier 1 -- the select list (gaps 1 and 2)

| # | Item | Status |
|---|---|---|
| **1** | `AggregateRef` node in `ExprNode`, emitted as `SUM("t"."c")`, so aggregates are expressible in `HAVING` as well as in a select list. | **done** |
| **2** | `SelectItem` (`op`, optional `member`, `distinct`) and a select list on `QueryPlan`; `select_sql()` honours it, falling back to every mapped column when empty. | **done** |
| **3** | `QueryPlan::group(MemberKey)` and `QueryPlan::having(Predicate)`, emitted in `GROUP BY` / `HAVING` position. | **done** |
| **4** | The grouping validation above, refused in `QueryPlan` so it applies to every caller, with a message naming the member. | **done** |
| **5** | Typed `Agg<R>`: `sum`, `avg`, `min`, `max`, `count`, `count_distinct`. Result types: `sum` follows the member (integral -> `std::int64_t`, otherwise `double`), `avg` is always `double`, `min`/`max` follow the member, `count` is `std::int64_t`. All but `count` come back optional, because an aggregate over no non-null rows is null. | **done** |
| **6** | `Query::select(...)` variadic over member pointers and `Agg<R>`, returning `std::vector<std::tuple<...>>` -- or `std::vector<M>` for a single item, since a one-element tuple is a nuisance at every call site. | **done** |
| **7** | `Query::group_by(...)`, `Query::having(Predicate)`, `Query::distinct()`, and an `order_by(Agg<R>)` overload so a grouped result can be ordered by its aggregate. | **done** |
| **8** | Scalar conveniences on `Query`: `sum/avg/min/max(member)` and `count(member)`, each one line over item 6. | **done** |
| **9** | `count()` under `distinct()` or `group_by()` must count result rows, not table rows: wrap in `SELECT COUNT(*) FROM (<select>) AS <alias>`. Today it would silently report the unfiltered row count. | **done** (fixed a real bug found by the live test) |
| **10** | Harden the MySQL driver's text-to-double path. `get_double` on a text-storage column uses `strtod`, which follows the host program's global C locale; under a comma-separator locale `12.34` becomes 12. Unreachable today (the `decimal` path reads text and parses with `from_chars`), but `AVG` returns `DECIMAL` on the MySQL family, so item 5 reaches it. | **done** (fixed; it was unreachable before this plan) |

## Tier 2 -- bulk update (gap 3)

| # | Item | Status |
|---|---|---|
| **11** | `Assignment` (member, value) and a typed `set(&T::m, v)` reusing the `Comparand` concept, so `set(&User::active, 5)` does not compile. | **done** |
| **12** | `QueryPlan::update_sql(assignments)`, refusing `take`/`skip` for the reason `delete_sql` already refuses them (SQLite cannot express `UPDATE ... LIMIT`), refusing an empty assignment list, and refusing assignment to a primary-key or identity column. | **done** |
| **13** | `Query::update(...)`, returning rows affected. | **done** |
| **14** | Document that a bulk write bypasses the change tracker, so entities already tracked in a `Context` go stale -- the same hazard `remove()` has, now stated in both places. | **done** |

## Tier 3 -- relationship filters (gap 4)

| # | Item | Status |
|---|---|---|
| **15** | `Exists` node in `ExprNode` (target table, correlation column pair, inner predicate, negated) and its emitter. | **done** |
| **16** | `QueryPlan::exists(navigation, predicate, negated)`, resolving the correlation from the `Navigation` the model already holds -- collection navigations correlate the target's foreign key to this table's key, reference navigations the other way round. | **done** |
| **17** | `Query::where_any(&T::nav, predicate)` and `Query::where_none(&T::nav, predicate)`, refusing a member that `describe()` does not declare as a navigation, with the same message shape `include()` uses. | **done** |
| **18** | The inner predicate resolves against the *target* entity, so `col(&Post::created_at)` inside a `User` query must work while `col(&User::email)` inside it must be refused -- the outer resolver's "only columns of the queried entity" rule cannot simply be reused. | **done** |

## Tier 4 -- the typed escape hatch (gap 5)

| # | Item | Status |
|---|---|---|
| **19** | `materialise_by_name`, mapping result columns to mapped columns by `column_name()`, refusing a result that is missing a mapped column and naming it. | **done** |
| **20** | `from_sql<T>(connection, model, sql, params)` -> `std::vector<T>`, by name. | **done** |
| **21** | `rows_from_sql<Ts...>(connection, sql, params)` -> `std::vector<std::tuple<Ts...>>`, positional, reusing the tuple reader from item 6. | **done** |
| **22** | `execute_sql(connection, sql, params)` -> rows affected, for a parameterised non-query. `Connection::execute` takes no parameters today, so the only parameterised write available is through an entity. | **done** |
| **23** | `Context` forwarders for all three, so raw SQL runs on the context's connection and inside its transaction without the caller reaching for `connection()`. | **done** |

## Tier 5 -- integration

| # | Item | Status |
|---|---|---|
| **24** | Emitter tests in `test_expr.cpp` and plan tests in `test_query.cpp` for every new node and clause, including the refusals. | **done** |
| **25** | Live round-trip tests in `query_roundtrip.h`, registered for SQLite, MySQL and MariaDB, covering each gap end to end against real data. | **done** |
| **26** | An engine-divergence test: the same grouped query that would return different numbers on SQLite and the MySQL family is refused identically on all three. | **done** |
| **27** | README and `docs/DESIGN.md`: the query surface section, and the reasoning for `EXISTS` over `JOIN` recorded beside D3. | **done** |

---

## What this plan deliberately does not add

**`JOIN` in the `FROM` clause.** Reading a child's columns into a parent's
result is what `include()` does, in a second statement, for the reasons D3
gives. Item 15 closes filtering, which is the part that had no expression at
all.

**Subquery `IN (SELECT ...)`.** `where_any` covers the same ground through a
declared relationship, and does it without asking the caller to spell out the
correlation.

**A deferred or lazily executed query.** Execution stays eager (D3): the SQL
that runs is still predictable from reading the call site, and every new
terminal here (`select`, `update`, the aggregates) runs exactly one statement.

**Window functions and `UNION`.** Not a portable subset worth the surface
area. Tier 4 is the answer for anything this shape.

---

## Notes on the outcome

**One mechanism carried two gaps, and that was the right call.** Aggregates
and projection are the same select list: `Aggregate{op, member, distinct}`
with `op == none` meaning a bare column. So `select(&Sale::region,
sum(&Sale::amount))` is one list through one code path, grouped aggregation
fell out rather than being built beside it, and the `GROUP BY` rule below is
checked in a single pass over a single list. The alternative -- a projection
API and an aggregation API -- would have needed that rule implemented twice
and kept in step.

**The grouping rule is the load-bearing part of this plan.** Everything else
here adds expression; item 4 subtracts it, and deliberately. The MySQL family
runs with `ONLY_FULL_GROUP_BY` and refuses a bare column that is neither
grouped nor aggregated; SQLite accepts it and answers from an arbitrary row
of the group. Passing that through would ship a query that works on a
developer's SQLite and quietly returns different numbers in production, which
is the precise failure this library exists to prevent. So it is refused
before any SQL is emitted, on every engine equally, with a message naming the
column and both halves of the way out. The refusal is checked over the select
list *and* the ordering, because a perfectly grouped select list with a bare
column in its `ORDER BY` is the version that gets written.

**Item 15 is an EXISTS and not a JOIN, and the reason is stronger than for
`include()`.** D3 declined a join for loading because it repeats the parent
once per child. For *filtering* a join would not merely repeat the parent, it
would change the answer: `take(10)` would bound child rows rather than
parents, `count()` would report matches rather than entities, and the
materialiser would hand back the same user once per qualifying post. `EXISTS`
keeps the `FROM` clause one table, so all three keep meaning what they meant,
and `a_relationship_filter_does_not_duplicate_the_parent` pins exactly that
against a fixture where one user has two matching children.

**Item 18 is the part that looks like a detail and is not.** The inner
predicate resolves against the target entity, which means the outer
resolver's one rule -- "only columns of the queried entity" -- is the rule
that must not be reused inside the subquery. Reusing it would have been the
obvious implementation and would have admitted `col(&User::active)` inside a
`posts` subquery, where it correlates to the outer row and matches every
child. It is refused, with a test.

The same care applies to the emitted brackets. An inner predicate is
parenthesised unconditionally, because it was lowered on its own and nothing
at the join point knows whether its top operator binds looser than the `AND`
it is attached to. Without the brackets, `author_id = users.id AND count > ?
OR title = ?` reads as `(... AND ...) OR title = ?` and the subquery matches
every post with that title, for every user -- a wrong answer that looks
entirely plausible. Two tests pin it, one at the emitter and one at the plan.

**Item 9 was not a documentation item -- it was a bug, and the live tests
found it.** `count()` under `DISTINCT` wraps the query in a derived table so
it counts result rows rather than table rows. The first version stood a
constant in for an absent projection, making the inner statement `SELECT
DISTINCT 1` -- which collapses every row to one. A `DISTINCT` query over
whole entities reported a count of 1, identically on SQLite, MySQL and
MariaDB. The fix names the real select list in both places;
`counting_a_distinct_query_with_no_projection_names_every_column` is the
regression test, and it is one of the six guards verified to fail when
disabled.

**Item 10 was latent and this plan made it reachable.** The MySQL driver read
a text-storage column into a `double` with `strtod`, which follows the host
program's global C locale: under a comma-separator locale `12.34` stops at
the point and becomes 12. Nothing reached it before, because the `decimal`
path deliberately reads text and parses with `from_chars`. `AVG` returns
`DECIMAL` on the MySQL family, so item 5 put it on the path of every average
a query can ask for. It now parses through a stream imbued with the classic
locale -- available everywhere, unlike the floating-point `from_chars` the
original comment was right to avoid.

**What `sum()` cannot carry is stated rather than hidden.** An integer column
totals to `std::int64_t` so an exact total stays exact past 2^53; the price
is a total that overflows 64 bits, which MySQL would have held as `DECIMAL`
and SQLite would have spilled to a float. Widening the return type to cover
it would make every ordinary total awkward to use, so the limit is
documented at the call site instead.

**Bulk writes refuse a key column.** `update()` bypasses the change tracker
by construction -- that is what makes it one statement -- and a set-based key
rewrite compounds it: the tracker cannot follow the row, and where foreign
keys are not enforced the children are silently orphaned. Changing a key is a
per-row decision with per-row consequences, so it goes through a `Context`
where those consequences are visible. Writing a null into a NOT NULL column
is refused in the same place, because at the server it arrives as a
constraint violation that names the column but not the call.

**Raw SQL maps by name and generated SQL maps by position.** Both are right
for their input. Generated SQL is emitted from the model's own declaration
order, so reading it positionally is fast and a column added out of band
cannot shift the mapping. A hand-written `SELECT` will not be in that order,
and reading it positionally puts values in the wrong fields wherever the
types happen to line up -- silently. Matching is exact first, then
case-insensitive over ASCII because the engine families disagree about column
case and about nothing else here; an ambiguous fold is reported rather than
guessed at, since a guess in a materialiser is a value in the wrong field.

**Six guards were verified by disabling them.** The grouping rule, the
grouped-query-with-no-select-list refusal, the `EXISTS` bracketing, the
by-name materialisation, the key-column refusal and the `count()` wrapper
were each switched off in turn behind a build gate, and each produced failing
tests naming exactly the behaviour it protects. The by-name disable failed to
build on the first attempt -- unreachable code under `/WX` -- and was
rewritten rather than counted, because a build failure proves nothing.
