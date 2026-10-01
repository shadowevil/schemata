window.SCHEMATA_DOCS = window.SCHEMATA_DOCS || [];

/* ===================================================================== *
 * Reference
 * ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'ddl',
  category: 'Reference',
  title: 'DDL generation',
  summary: 'Every statement Schemata can emit for a schema object, and the dialect decisions baked into each.',
  keywords: ['ddl', 'CREATE TABLE', 'ALTER TABLE', 'ADD COLUMN', 'MODIFY COLUMN', 'DROP',
             'create_table_sql', 'column_definition_sql', 'column_type_sql', 'add_column_sql',
             'modify_column_sql', 'drop_column_sql', 'create_index_sql', 'drop_index_sql',
             'rename_table_sql', 'ColumnCollations', 'trigger', 'AUTOINCREMENT',
             'uses_inline_identity_key', 'implicit_unique_index_name'],
  body: String.raw`
<h2 id="pure">Pure string production</h2>

<p>Nothing in <code>&lt;schemata/sql/ddl.h&gt;</code> touches a connection, so every statement
Schemata can emit is testable against a golden expectation with no database present. That is
where the majority of dialect regressions get caught.</p>

<h2 id="types">column_type_sql()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::string column_type_sql(const Column&amp; column, Dialect dialect);</div>
  <div class="api-body">
    <p>The pivot of the type system. <code>ColumnType</code> is engine-neutral; this is the
    <em>only</em> place that knows what each engine calls it. See
    <a href="#/types">Column types</a> for the full table.</p>
  </div>
</div>

<h2 id="collations">ColumnCollations</h2>

<div class="api">
  <div class="api-sig">class schemata::ColumnCollations {
    void set(std::string_view column, std::string_view collation);
    [[nodiscard]] std::string_view get(std::string_view column) const noexcept;
    [[nodiscard]] bool empty() const noexcept;
};</div>
  <div class="api-body">
    <p>The engine's own collation for each column of one table, by column name.</p>
    <p>Collation aliases are a <em>model</em> concept and resolving one needs the model, so
    nothing in this header ever sees an alias: by the time DDL is generated, a collation is
    whatever this engine calls it, or nothing at all. That is what keeps these functions pure
    string production.</p>
    <p>Two things put an entry in here, and they are indistinguishable by the time they
    arrive: a collation the model asked for, and one the database already had that a rewrite
    must not destroy.</p>
  </div>
</div>

<h2 id="definition">column_definition_sql()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::string column_definition_sql(const Column&amp;   column,
                                               Dialect          dialect,
                                               bool             inline_primary_key,
                                               std::string_view collation = {});</div>
  <div class="api-body">
    <p>One column's definition as it appears inside <code>CREATE TABLE</code>.</p>
    <p><code>inline_primary_key</code> asks for SQLite's special form, where a single integer
    identity key must be spelled <code>INTEGER PRIMARY KEY AUTOINCREMENT</code> on the column
    itself rather than in a separate clause.</p>
    <p><code>collation</code> is the engine's own name, emitted verbatim as
    <code>COLLATE &lt;name&gt;</code> and refused outright if it is not a bare word.</p>
  </div>
</div>

<div class="danger-note">
  <span class="note-title">The collation parameter defaults to nothing, and that is a trap worth naming</span>
  <p>It defaults so that a caller rendering a column <em>for its own sake</em> &mdash; a test,
  a tool printing DDL &mdash; need not carry one.</p>
  <p><strong>Any caller emitting a statement that will run against a live table must pass
  it</strong>, including when the model says nothing: a <code>MODIFY</code> that omits the
  collation resets the column to the table default, and a rebuild regenerates the table
  without it. <code>collation_for()</code> in the differ is what works out which value that
  is.</p>
</div>

<h2 id="create">create_table_sql()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::string create_table_sql(const Table&amp; table, Dialect dialect,
                                          const ColumnCollations&amp; collations = {});</div>
  <div class="api-body">
    <p>Includes primary key and foreign key clauses.</p>
    <p><strong>Unique constraints are not emitted here.</strong> They are emitted as unique
    indexes by <code>table_index_statements</code>, because that is how both engines report
    them when read back: MySQL lists them in <code>STATISTICS</code> and SQLite in
    <code>pragma_index_list</code>. Emitting them the way they are read is what keeps the
    differ from seeing drift that is not there.</p>
  </div>
</div>

<h2 id="alters">Alterations</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::string add_column_sql(std::string_view table, const Column&amp; column,
                                        Dialect dialect, std::string_view collation = {});

[[nodiscard]] std::string modify_column_sql(std::string_view table, const Column&amp; column,
                                            Dialect dialect, std::string_view collation = {});

[[nodiscard]] std::string drop_column_sql(std::string_view table, std::string_view column,
                                          Dialect dialect);

[[nodiscard]] std::string drop_table_sql(std::string_view table, Dialect dialect);

[[nodiscard]] std::string rename_table_sql(std::string_view from, std::string_view to,
                                           Dialect dialect);</div>
  <div class="api-body">
    <p><code>rename_table_sql</code> is the one <code>ALTER</code> all three engines agree
    on.</p>
    <p><code>modify_column_sql</code> is <strong>MySQL family only</strong>. SQLite has no
    equivalent at all, which is why the differ has to be able to express a table rebuild rather
    than only a list of ALTERs.</p>
    <p><code>add_column_sql</code> is more restricted on SQLite: the column cannot be a primary
    key or unique, and cannot be <code>NOT NULL</code> without a default. Callers that need
    those must rebuild the table.</p>
  </div>
</div>

<h2 id="indexes">Indexes</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::vector&lt;std::string&gt; table_index_statements(const Table&amp;, Dialect);

[[nodiscard]] std::string create_index_sql(std::string_view table, const Index&amp;, Dialect);
[[nodiscard]] std::string drop_index_sql(std::string_view table, std::string_view index,
                                         Dialect dialect);

[[nodiscard]] std::string implicit_unique_index_name(std::string_view table,
                                                     std::string_view column);</div>
  <div class="api-body">
    <p><code>table_index_statements</code> gives every index a table needs, including those
    implied by a column marked <code>unique()</code>.</p>
    <p><code>implicit_unique_index_name</code> is deterministic, so the differ can match what
    it reads back against what the model implies. <code>validate()</code> checks the generated
    name too &mdash; it would otherwise never pass through an identifier check.</p>
  </div>
</div>

<h2 id="triggers">Triggers</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::vector&lt;std::string&gt; table_trigger_statements(const Table&amp;, Dialect);
[[nodiscard]] std::string on_update_trigger_name(std::string_view table,
                                                 std::string_view column);</div>
  <div class="api-body">
    <p>The triggers a table needs that its column definitions could not express.</p>
    <p><strong>Empty on the MySQL family</strong>, which says
    <code>ON UPDATE CURRENT_TIMESTAMP</code> in the column itself. SQLite has no such clause,
    so a column that asks for it gets an <code>AFTER UPDATE</code> trigger instead &mdash; one
    per column, named after it, so that adding or dropping one touches nothing else.</p>
  </div>
</div>

<h2 id="fks">Foreign keys</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::string add_foreign_key_sql(std::string_view table, const ForeignKey&amp;,
                                             Dialect dialect);
[[nodiscard]] std::string drop_foreign_key_sql(std::string_view table, std::string_view name,
                                               Dialect dialect);</div>
</div>

<h2 id="inline-key">uses_inline_identity_key()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] bool uses_inline_identity_key(const Table&amp; table, Dialect dialect);</div>
  <div class="api-body">
    <p>True when a single integer identity primary key must be declared inline. SQLite's
    <code>AUTOINCREMENT</code> is only legal on a column declared exactly
    <code>INTEGER PRIMARY KEY</code>, so such a table cannot use a separate primary key
    clause &mdash; which is also why <code>validate()</code> refuses an identity column inside
    a composite key on SQLite.</p>
  </div>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'dml',
  category: 'Reference',
  title: 'DML generation',
  summary: 'INSERT, UPDATE and DELETE for one entity — the type-erased layer the change tracker is built on.',
  keywords: ['dml', 'INSERT', 'UPDATE', 'DELETE', 'insert_statement', 'update_statement',
             'delete_statement', 'capture', 'identity_column', 'snapshot', 'bound parameter',
             'materialise', 'read_column'],
  body: String.raw`
<div class="note">
  <span class="note-title">One row at a time</span>
  <p>Everything here addresses a single entity by its key, which is what the change tracker
  needs. For a statement that writes or deletes a whole matching set in one go, see
  <a href="#/queries/update">Query::update()</a> and
  <a href="#/queries/remove">Query::remove()</a>.</p>
</div>

<h2 id="shape">Type-erased on purpose</h2>

<p>Everything in <code>&lt;schemata/sql/dml.h&gt;</code> takes an entity as
<code>const void*</code> alongside its <code>Table</code>, reaching the fields through the
type-erased accessors the model holds. So <strong>none of it is a template</strong>, all of it
compiles once, and all of it is testable without a database: a statement and its parameter list
are just a value to compare against.</p>

<div class="danger-note">
  <span class="note-title">No value is ever interpolated</span>
  <p>Every column value, and every key value in a <code>WHERE</code> clause, is a bound
  parameter.</p>
</div>

<h2 id="capture">capture()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::vector&lt;Value&gt; capture(const Table&amp; table, const void* entity);</div>
  <div class="api-body">
    <p>Every mapped column's current value, in declaration order. This is what the
    <a href="#/tracking">change tracker</a> snapshots so it can tell later which columns
    actually changed.</p>
  </div>
</div>

<h2 id="insert">insert_statement()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] SqlFragment insert_statement(const Table&amp; table, const void* entity,
                                           Dialect dialect);</div>
  <div class="api-body">
    <p>An identity column is <strong>omitted</strong> so the engine generates it. Its value is
    read back afterwards and written into the entity, which is precisely why it must not be
    sent: a zero would otherwise be taken as the key the caller wanted.</p>
  </div>
</div>

<h2 id="update">update_statement()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::optional&lt;SqlFragment&gt;
update_statement(const Table&amp; table, const void* entity,
                 const std::vector&lt;Value&gt;&amp; before, Dialect dialect);</div>
  <div class="api-body">
    <p><code>UPDATE &hellip; SET &hellip; WHERE &lt;key&gt;</code>, naming <strong>only the
    columns that changed</strong>.</p>
    <p>Returns nothing when no column differs from <code>before</code>, so an unchanged entity
    costs no round trip at all.</p>
  </div>
</div>

<h2 id="delete">delete_statement()</h2>

<div class="api">
  <div class="api-sig"><span class="tok-comment">// By the entity's current key -- for a one-off delete of something never tracked.</span>
[[nodiscard]] SqlFragment delete_statement(const Table&amp;, const void* entity, Dialect);

<span class="tok-comment">// By the snapshotted key -- the form to use for a tracked entity.</span>
[[nodiscard]] SqlFragment delete_statement(const Table&amp;, const std::vector&lt;Value&gt;&amp; before,
                                           Dialect);</div>
  <div class="api-body">
    <p>The second is the counterpart to <code>update_statement</code>, and the difference
    matters: the key in the <code>WHERE</code> has to be the row's key <em>as the database has
    it</em>. Taking it from the entity would address whatever the caller last assigned, which
    may be an entirely different row.</p>
  </div>
</div>

<h2 id="identity">identity_column()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] const Column* identity_column(const Table&amp; table);</div>
  <div class="api-body">
    <p>The single identity column, if this table has one. Used to decide whether a generated
    key needs reading back after an insert. Null when the key is supplied by the caller.</p>
  </div>
</div>

<h2 id="materialise">Reading rows back</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] Value read_column(const driver::Statement&amp; row, int index, ColumnType type);

void materialise(const Table&amp; table, const driver::Statement&amp; row, void* entity);

template &lt;typename T&gt;
void materialise_into(const Table&amp; table, const driver::Statement&amp; row, T&amp; entity);</div>
  <div class="api-body">
    <p><strong>The model's <code>ColumnType</code> decides which accessor is called</strong>,
    not the engine's idea of what it stored. That matters on SQLite, where a column has an
    affinity rather than a type and a value written as an integer can come back declared as
    anything: asking for what the model declared keeps the two engines returning the same thing
    for the same schema.</p>
    <p>Conversion to the C++ type happens afterwards, in <code>ValueConverter</code>, which is
    where a boolean stored as an integer or a timestamp stored as text is put back
    together.</p>
    <p>Columns are read <strong>positionally</strong> in the model's declaration order, which
    is the order <code>QueryPlan::select_sql()</code> names them. Nothing is matched by name at
    run time, so a column added to the table out of band cannot shift the mapping.</p>
  </div>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'errors',
  category: 'Reference',
  title: 'Errors',
  summary: 'The exception hierarchy, what raises each, and why some failures are not exceptions at all.',
  keywords: ['error', 'exception', 'database_error', 'connection_error', 'query_error',
             'constraint_violation', 'unique_violation', 'foreign_key_violation',
             'not_null_violation', 'check_violation', 'query_build_error', 'schema_error',
             'migration_error', 'sqlstate', 'native_code', 'catch'],
  body: String.raw`
<h2 id="why">Why exceptions, and why not everywhere</h2>

<p>Schemata reports failure through exceptions rather than a result type. C++20 has no
<code>std::expected</code>, so a result type would have to be hand-rolled, and it would then
appear in the return type of every function that can fail &mdash; which is most of them.</p>

<p>The usual argument against exceptions here is that a constraint violation is an
<em>expected</em> outcome rather than an exceptional one. That is true, and the answer is API
shape rather than return types: <strong>operations whose failure is routine are spelled so that
failure is not an error at all.</strong></p>

<div class="table-wrap">
<table>
<thead><tr><th>Routine outcome</th><th>How it is spelled</th></tr></thead>
<tbody>
<tr><td>A row is not there</td><td><code>find()</code> and <code>first()</code> return <code>std::optional&lt;T&gt;</code></td></tr>
<tr><td>Nothing matches</td><td><code>any()</code> returns <code>false</code>; <code>count()</code> returns 0</td></tr>
<tr><td>Nothing changed</td><td><code>update_statement()</code> returns <code>std::nullopt</code>; <code>save_changes()</code> returns 0</td></tr>
<tr><td>The model has problems</td><td><code>validate()</code> returns a vector of messages</td></tr>
<tr><td>The schema has drifted</td><td><code>verify_schema()</code> returns a <code>SchemaDiff</code></td></tr>
</tbody>
</table>
</div>

<p>Only genuine faults raise: a dropped connection, a violated constraint, a malformed
migration.</p>

<h2 id="hierarchy">The hierarchy</h2>

<pre><code data-lang="text">std::runtime_error
 └─ schemata::error
     ├─ schemata::database_error          + dialect(), native_code(), sqlstate(), retryable()
     │   ├─ schemata::connection_error
     │   ├─ schemata::query_error
     │   │   ├─ schemata::lock_timeout
     │   │   └─ schemata::deadlock
     │   └─ schemata::constraint_violation
     │       ├─ schemata::unique_violation
     │       ├─ schemata::foreign_key_violation
     │       ├─ schemata::not_null_violation
     │       └─ schemata::check_violation
     ├─ schemata::query_build_error
     ├─ schemata::conversion_error
     ├─ schemata::schema_error
     └─ schemata::migration_error</code></pre>

<p>Fine-grained on purpose, so that catching precisely is possible without inspecting strings
or native codes.</p>

<h2 id="database-error">database_error</h2>

<div class="api">
  <div class="api-sig">class schemata::database_error : public error {
    Dialect            dialect()     const noexcept;
    int                native_code() const noexcept;
    const std::string&amp; sqlstate()    const noexcept;
    virtual bool       retryable()   const noexcept;
};</div>
  <div class="api-body">
    <p>A failure reported by the server or the client library. It carries the native error code
    and SQLSTATE alongside the message, because the normalisation into the subclasses below is
    necessarily <em>incomplete</em>: engines invent codes faster than any mapping can track
    them.</p>
    <p><code>sqlstate()</code> is empty on SQLite, which does not supply one.</p>
    <p><code>retryable()</code> is true for a <code>deadlock</code> and a
    <code>lock_timeout</code> &mdash; except SQLite's plain <code>SQLITE_LOCKED</code>, the
    connection's own conflict (a <code>DROP TABLE</code> while a read of the table is open on
    it), which no wait ends &mdash; and false for every other failure, which running the work
    again would meet again. After a deadlock the work is the whole transaction; after a lock-wait
    timeout it is the statement, unless <code>innodb_rollback_on_timeout</code> took the
    transaction too &mdash; <code>Connection::transaction_loss()</code> says which.</p>
  </div>
</div>

<h2 id="lock-timeout">lock_timeout</h2>

<div class="api">
  <div class="api-sig">class schemata::lock_timeout : public query_error {};</div>
  <div class="api-body">
    <p>A statement waited for a lock another connection held, and gave up: SQLite's
    <code>SQLITE_BUSY</code> or <code>SQLITE_LOCKED</code> in any extended form, or error 1205 on
    MySQL and MariaDB. The statement did not run, so this is the failure that trying again
    cures &mdash; except plain <code>SQLITE_LOCKED</code> (native code 6), a lock the
    connection itself holds, for which <code>retryable()</code> says false.</p>
    <p>A <code>query_error</code>, so a handler for that still catches it. It says nothing about
    the transaction around the statement &mdash; under the default
    <code>innodb_rollback_on_timeout=0</code> a 1205 leaves it open &mdash; which is what
    <code>Connection::transaction_loss()</code> is for. A deadlock (1213) is a
    <code>deadlock</code>.</p>
    <p>SQLite's busy timeout is a wait, not a queue: beside another process that writes
    continuously, a writer can lose every try until the timeout runs out. Code writing beside
    a co-tenant should expect this and retry.</p>
  </div>
</div>

<h2 id="deadlock">deadlock</h2>

<div class="api">
  <div class="api-sig">class schemata::deadlock : public query_error {};</div>
  <div class="api-body">
    <p>InnoDB found two transactions each waiting for a lock the other held and ended this one:
    error 1213 on MySQL and MariaDB, SQLSTATE 40001. The whole transaction was rolled back, not
    the statement alone, and <code>Connection::transaction_loss()</code> says
    <code>rolled_back</code>: retry the transaction from its start.</p>
    <p>A <code>query_error</code>, which is what a deadlock was raised as before it had a name,
    so a handler for that still catches it, and <code>native_code()</code> is still 1213. SQLite
    raises none: the second of two writers that both read is refused at once with
    <code>SQLITE_BUSY</code>, a <code>lock_timeout</code>.</p>
  </div>
</div>

<h2 id="constraints">Constraint violations</h2>

<div class="tip">
  <span class="note-title">Normalised across engines</span>
  <p>The same logical violation raises the same C++ type whether it came from SQLite, MySQL or
  MariaDB &mdash; even though the three report entirely unrelated numbers for it.</p>
</div>

<pre><code data-lang="cpp"><span class="tok-key">try</span> {
    db.add(user);
    db.save_changes();
} <span class="tok-key">catch</span> (<span class="tok-key">const</span> schemata::unique_violation&amp; e) {
    <span class="tok-key">return</span> conflict(<span class="tok-str">"that email is already registered"</span>);
} <span class="tok-key">catch</span> (<span class="tok-key">const</span> schemata::foreign_key_violation&amp; e) {
    <span class="tok-key">return</span> bad_request(<span class="tok-str">"the referenced record does not exist"</span>);
} <span class="tok-key">catch</span> (<span class="tok-key">const</span> schemata::database_error&amp; e) {
    <span class="tok-comment">// Everything the normalisation did not recognise.</span>
    log(<span class="tok-str">"{} [{}] {}"</span>, schemata::to_string(e.dialect()), e.native_code(), e.what());
    <span class="tok-key">throw</span>;
}</code></pre>

<h2 id="build">query_build_error</h2>

<div class="api">
  <div class="api-sig">class schemata::query_build_error : public error {};</div>
  <div class="api-body">
    <p>A query could not be built, so <strong>nothing was sent to the server</strong>. Distinct
    from <code>query_error</code>, which is the server rejecting a statement: this is Schemata
    rejecting one first. It carries no native code because no engine was involved.</p>
  </div>
</div>

<p>Raised when:</p>
<ul>
  <li>The entity is not registered in the model.</li>
  <li><code>find()</code> is used on a composite primary key.</li>
  <li><code>include()</code> names a member that is not a navigation, or
      <code>where_any()</code> / <code>where_none()</code> does.</li>
  <li><code>remove()</code> or <code>update()</code> is combined with <code>take()</code> or
      <code>skip()</code>, or with a clause that shapes a result set
      (<code>select()</code>, <code>group_by()</code>, <code>having()</code>,
      <code>distinct()</code>).</li>
  <li><code>update()</code> is given nothing to set, assigns a key column, or writes null
      into a NOT NULL one &mdash; see
      <a href="#/queries/update">Query::update()</a>.</li>
  <li><code>select()</code> is combined with <code>include()</code>.</li>
  <li>A grouped query names a column that is neither grouped nor aggregated, in its select
      list or its ordering &mdash; the one refusal that exists because the engines would
      <em>disagree</em> rather than because one of them would fail. See
      <a href="#/aggregates/refusal">Aggregates and grouping</a>.</li>
  <li>The inner predicate of <code>where_any()</code> names a column of the queried entity
      rather than the related one, where it would not be in scope.</li>
  <li>A raw <code>from_sql</code> result is missing a mapped column, or carries two whose
      names differ from it only in case; or <code>rows_from_sql</code> asks for more columns
      than the statement returns &mdash; see <a href="#/raw-sql">Raw SQL</a>.</li>
  <li>A comparand does not fit the column's type &mdash; see
      <a href="#/predicates">Predicates</a>.</li>
  <li>A date or timestamp that no engine could read back would be stored, compared or looked
      up: a <code>schemata::date{}</code> (0000-00-00), a day its month does not have, or a
      year outside 0000&ndash;9999.</li>
</ul>

<h2 id="conversion">conversion_error</h2>

<div class="api">
  <div class="api-sig">class schemata::conversion_error : public error {};</div>
  <div class="api-body">
    <p>A value read from the database is not one the C++ type it maps to can hold &mdash; a
    <code>0000-00-00</code> in a date column, or a timestamp past the year 9999 that other code
    wrote. The materialiser names the column, as in
    <code>reading 'orders.due': '0000-00-00' is not a valid date</code>. Also raised by
    <code>parse_timestamp()</code> and <code>parse_date()</code>.</p>
    <p>Not a <code>query_build_error</code>, because the query did reach the server, and not a
    <code>database_error</code>, because nothing went wrong there; it carries no native
    code.</p>
  </div>
</div>

<h2 id="schema">schema_error</h2>

<div class="api">
  <div class="api-sig">class schemata::schema_error : public error {};</div>
  <div class="api-body">
    <p>The live schema is not what the model expects, and healing it was not permitted &mdash;
    either because <code>verify_schema()</code> only reports, or because the diff contained a
    destructive operation that was not opted into.</p>
    <p>Also raised by <code>migrate()</code> for a migration list or recorded history that
    does not hold together &mdash; a missing, duplicate or over-long id, two ids differing
    only in case, a pending id matching a recorded one except in case, an applied migration
    whose statements changed, a new one sorting before one already applied, a statement string
    holding two statements, a history row that vanished while its migration ran &mdash; and
    when another process holds the migration lock. A statement the engine rejects is the
    engine's own <code>query_error</code>.</p>
  </div>
</div>

<h2 id="migration">migration_error</h2>

<div class="api">
  <div class="api-sig">class schemata::migration_error : public error {};</div>
  <div class="api-body">
    <p><code>migrate()</code> was called inside a transaction the caller opened. On MySQL and
    MariaDB its DDL would commit that transaction implicitly and a later rollback would do
    nothing, so it refuses before reading or writing anything.</p>
    <p>Narrower than its name: every other refusal <code>migrate()</code> makes is a
    <a href="#/errors">schema_error</a>.</p>
  </div>
</div>

<h2 id="std">Errors that are not schemata::error</h2>

<div class="table-wrap">
<table>
<thead><tr><th>Exception</th><th>Raised by</th></tr></thead>
<tbody>
<tr><td><code>std::logic_error</code></td>
    <td>A <code>describe()</code> that never called <code>table()</code>.</td></tr>
<tr><td><code>std::invalid_argument</code></td>
    <td><code>quote_identifier()</code> on an empty name or one containing a NUL.</td></tr>
<tr><td><code>std::bad_variant_access</code></td>
    <td>A <code>Value</code> accessor called for the wrong alternative.</td></tr>
</tbody>
</table>
</div>

<p>Each of these indicates a defect in the program rather than a runtime condition, which is
why they are standard exceptions rather than part of Schemata's own hierarchy.</p>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'dialects',
  category: 'Reference',
  title: 'Dialects, identifiers and the driver',
  summary: 'Dialect and ServerVersion, the identifier and collation guards, and the two abstract classes a backend implements.',
  keywords: ['Dialect', 'sqlite', 'mysql', 'mariadb', 'is_mysql_family', 'identifier_delimiter',
             'ServerVersion', 'parse_server_version', 'quote_identifier', 'identifier_problem',
             'collation_problem', 'max_identifier_length', 'injection', 'Connection',
             'Statement', 'bind', 'step', 'savepoint', 'is_alive', 'version'],
  body: String.raw`
<h2 id="dialect">Dialect</h2>

<div class="api">
  <div class="api-sig">enum class schemata::Dialect { sqlite, mysql, mariadb };

constexpr std::string_view to_string(Dialect) noexcept;
constexpr bool             is_mysql_family(Dialect) noexcept;
constexpr char             identifier_delimiter(Dialect) noexcept;</div>
  <div class="api-body">
    <p>MySQL and MariaDB share a client API and the bulk of their syntax, but they diverge
    enough in DDL and feature availability to be tracked separately.</p>
    <p><strong>The dialect a connection reports is determined at runtime from the server
    version string, not from which archive you linked.</strong></p>
    <p><code>identifier_delimiter</code> is a backtick on the MySQL family and a double quote
    on SQLite. SQLite also accepts backticks and square brackets for compatibility, but
    Schemata emits the standard form.</p>
  </div>
</div>

<h2 id="version">ServerVersion</h2>

<div class="api">
  <div class="api-sig">struct schemata::ServerVersion {
    int major = 0, minor = 0, patch = 0;
    auto operator&lt;=&gt;(const ServerVersion&amp;) const = default;
    [[nodiscard]] bool known() const noexcept;    <span class="tok-comment">// false when nothing parsed</span>
};

[[nodiscard]] ServerVersion parse_server_version(std::string_view reported);</div>
  <div class="api-body">
    <p>Parses the leading <code>major[.minor[.patch]]</code>. Anything after the numbers is
    ignored, and a string that does not start with a digit gives an <em>unknown</em> version
    rather than an error: a server that will not say what it is should not stop anything from
    running.</p>
    <p><strong>Gate on a known version or not at all &mdash; never on a guess.</strong></p>
  </div>
</div>

<h2 id="identifiers">Identifiers: the real injection surface</h2>

<div class="danger-note">
  <span class="note-title">SQL has no way to parameterise a table or column name</span>
  <p>Bound parameters are values only. Identifiers are therefore the one place where text
  reaches the server as <em>syntax</em> rather than as data, which makes them the real injection
  surface in any mapping library.</p>
  <p>Schemata closes that surface <strong>structurally rather than by filtering</strong>: no
  public API accepts a caller-supplied identifier string, every identifier originates in the
  model, and every identifier is quoted on emit.</p>
</div>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::string quote_identifier(std::string_view name, Dialect d);</div>
  <div class="api-body">
    <p>Escaping is by <strong>delimiter doubling</strong>, which is the complete and standard
    escape in both families: a backtick inside a MySQL identifier becomes two backticks, a
    double quote inside a SQLite identifier becomes two double quotes. The result is therefore
    safe for any input that is a valid C++ string without an embedded NUL.</p>
    <p>Throws <code>std::invalid_argument</code> if the name is empty or contains a NUL. Both
    indicate a defect in the model rather than bad user input, so they are programmer errors and
    are reported as such. <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::optional&lt;std::string&gt; identifier_problem(std::string_view name, Dialect d);
[[nodiscard]] std::optional&lt;std::string&gt; collation_problem(std::string_view name);

[[nodiscard]] constexpr std::size_t max_identifier_length(Dialect) noexcept;   <span class="tok-comment">// 64</span></div>
  <div class="api-body">
    <p><code>identifier_problem</code> is distinct from quoting: <strong>quoting makes an
    identifier safe, this makes it legal</strong>. A name that passes quoting may still be
    rejected by the server for being too long or ending in a space, and it is better to catch
    that while building the model than at migration time.</p>
    <p><code>collation_problem</code> guards the second surface. A collation cannot be portably
    quoted &mdash; MySQL accepts a bare word or a string literal, SQLite accepts only a bare
    word &mdash; so it is refused unless it is letters, digits and underscores. Every real
    collation on all three engines already is:
    <code>utf8mb4_0900_ai_ci</code>, <code>utf8mb4_uca1400_ai_ci</code>, <code>NOCASE</code>,
    <code>BINARY</code>, <code>RTRIM</code>.</p>
    <p>MySQL and MariaDB cap identifiers at 64 characters. SQLite imposes no limit of its own
    beyond the statement length limit, so Schemata applies the MySQL cap everywhere: a model
    that stays portable is worth more than a few extra characters in a column name.</p>
  </div>
</div>

<h2 id="connection">driver::Connection</h2>

<p>The only thing <code>sch_core</code> knows about a backend. Each engine project supplies an
implementation and a factory function; <code>sch_core</code> never includes a vendor header and
never links a vendor library.</p>

<div class="api">
  <div class="api-sig">class schemata::driver::Connection {
    <span class="tok-comment">// identity</span>
    virtual Dialect     dialect() const noexcept = 0;
    virtual std::string server_version() const   = 0;

    <span class="tok-comment">// statements</span>
    virtual std::unique_ptr&lt;Statement&gt; prepare(std::string_view sql) = 0;
    virtual void         execute(std::string_view sql) = 0;   <span class="tok-comment">// no rows; DDL only</span>
    virtual std::int64_t affected_rows()  const = 0;
    virtual std::int64_t last_insert_id() const = 0;

    <span class="tok-comment">// transactions -- prefer the RAII Transaction guard</span>
    virtual void begin()    = 0;
    virtual void commit()   = 0;
    virtual void rollback() = 0;
    virtual void savepoint(std::string_view name)         = 0;
    virtual void release_savepoint(std::string_view name) = 0;
    virtual void rollback_to(std::string_view name)       = 0;

    <span class="tok-comment">// health</span>
    virtual bool is_alive() = 0;
};</div>
  <div class="api-body">
    <p><code>execute()</code> is for DDL and bookkeeping only. Everything carrying a value goes
    through <code>prepare()</code> and bound parameters: <strong>there is no interpolation path
    in the query API, and this is not one.</strong></p>
    <p><code>is_alive()</code> is what the pool checks on checkout. MySQL closes idle
    connections after <code>wait_timeout</code>, eight hours by default, and a pool that hands
    out a dead connection is worse than no pool at all.</p>
  </div>
</div>

<div class="danger-note">
  <span class="note-title">A Connection is not thread-safe and must not be shared</span>
  <p>Not a restriction Schemata invents: the MySQL C API requires one connection per thread,
  and SQLite's threading modes make sharing a handle a runtime configuration question rather
  than a guarantee. Concurrency is <a href="#/pool">ConnectionPool's</a> job.</p>
</div>

<h2 id="statement">driver::Statement</h2>

<div class="api">
  <div class="api-sig">class schemata::driver::Statement {
    <span class="tok-comment">// binding -- zero-based</span>
    virtual void bind_null(int index) = 0;
    virtual void bind(int index, bool value)                       = 0;
    virtual void bind(int index, std::int64_t value)               = 0;
    virtual void bind(int index, std::uint64_t value)              = 0;
    virtual void bind(int index, double value)                     = 0;
    virtual void bind(int index, std::string_view value)           = 0;
    virtual void bind(int index, std::span&lt;const std::byte&gt; value) = 0;
    virtual int  parameter_count() const = 0;

    <span class="tok-comment">// execution</span>
    [[nodiscard]] virtual bool step() = 0;    <span class="tok-comment">// false when exhausted</span>
    virtual void reset() = 0;                 <span class="tok-comment">// keep the plan, clear the bindings</span>

    <span class="tok-comment">// results -- zero-based</span>
    virtual int         column_count() const     = 0;
    virtual std::string column_name(int) const   = 0;
    virtual bool         is_null(int) const      = 0;
    virtual bool         get_bool(int) const     = 0;
    virtual std::int64_t get_int64(int) const    = 0;
    virtual double       get_double(int) const   = 0;
    virtual std::string  get_string(int) const   = 0;
    virtual std::vector&lt;std::byte&gt; get_blob(int) const = 0;
};</div>
  <div class="api-body">
    <p><strong>Parameter and column indices are both zero-based.</strong> SQLite numbers its
    parameters from one and its columns from zero, in the same API; that inconsistency is
    normalised away here rather than passed on.</p>
    <p>Bound values are copied or otherwise made safe by the implementation, so a caller's
    buffer need not outlive the bind call.</p>
    <p>The unsigned binding is separate from the signed one because above 2<sup>63</sup> the
    two disagree about what the top bit means, and only the driver knows whether its engine has
    anywhere to put the difference. The MySQL family does; SQLite's driver throws rather than
    storing a value that would read back negative.</p>
  </div>
</div>

<h2 id="version-lib">Library version</h2>

<div class="api">
  <div class="api-sig">inline constexpr int schemata::version_major = 0;
inline constexpr int schemata::version_minor = 1;
inline constexpr int schemata::version_patch = 0;

[[nodiscard]] std::string_view schemata::version() noexcept;   <span class="tok-comment">// "0.1.0"</span></div>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'headers',
  category: 'Reference',
  title: 'Headers and symbol index',
  summary: 'Which header declares what, and an A–Z of every public name with a link to where it is explained.',
  keywords: ['header', 'include', 'schemata.h', 'umbrella', 'index', 'symbol', 'A-Z',
             'namespace', 'sch_core', 'sch_sqlite', 'sch_mysql', 'sch_mariadb'],
  body: String.raw`
<h2 id="umbrella">The umbrella header</h2>

<div class="api">
  <div class="api-sig"><span class="tok-pp">#include</span> <span class="tok-str">&lt;schemata/schemata.h&gt;</span></div>
  <div class="api-body">
    <p>Pulls in everything that is backend-agnostic: the model, the query DSL, the schema
    differ and the context.</p>
    <p>It deliberately declares <strong>no connection factory</strong>, because choosing a
    backend is a link-time decision rather than a preprocessor one. Include the header for the
    engine you want alongside it.</p>
  </div>
</div>

<h2 id="map">Which header declares what</h2>

<div class="table-wrap">
<table>
<thead><tr><th>Header</th><th>Declares</th></tr></thead>
<tbody>
<tr><td><code>core/types.h</code></td>
    <td><code>ColumnType</code>, <code>ReferentialAction</code>, <code>timestamp</code>,
        <code>date</code>, <code>Blob</code>, the sizing constants,
        <code>is_integer</code>, <code>is_unsigned</code>, <code>integer_width</code></td></tr>
<tr><td><code>core/value.h</code></td>
    <td><code>Value</code>, <code>format_timestamp</code>, <code>parse_timestamp</code>,
        <code>format_date</code>, <code>parse_date</code></td></tr>
<tr><td><code>core/converter.h</code></td>
    <td><code>ValueConverter</code>, <code>Storable</code></td></tr>
<tr><td><code>core/error.h</code></td><td>the whole exception hierarchy</td></tr>
<tr><td><code>core/identifier.h</code></td>
    <td><code>quote_identifier</code>, <code>identifier_problem</code>,
        <code>collation_problem</code>, <code>max_identifier_length</code></td></tr>
<tr><td><code>core/version.h</code></td><td><code>version()</code> and the version constants</td></tr>
<tr><td><code>model/model.h</code></td>
    <td><code>Model</code>, <code>Table</code>, <code>Column</code>, <code>Index</code>,
        <code>ForeignKey</code>, <code>Navigation</code>, <code>Collations</code>,
        <code>MemberKey</code>, <code>member_key</code></td></tr>
<tr><td><code>model/entity.h</code></td>
    <td><code>Entity</code>, <code>EntityBuilder</code>, <code>ColumnBuilder</code>, the
        <code>SCH_</code> macros</td></tr>
<tr><td><code>sql/dialect.h</code></td>
    <td><code>Dialect</code>, <code>is_mysql_family</code>,
        <code>identifier_delimiter</code>, <code>ServerVersion</code>,
        <code>parse_server_version</code></td></tr>
<tr><td><code>sql/expr.h</code></td>
    <td><code>col</code>, <code>Predicate</code>, the comparison operators,
        <code>like</code>, <code>in</code>, <code>not_in</code>, <code>is_null</code>,
        <code>is_not_null</code>, <code>SqlFragment</code>, <code>emit_expr</code>,
        <code>Agg</code>, <code>count</code>, <code>count_distinct</code>,
        <code>sum</code>, <code>avg</code>, <code>minimum</code>, <code>maximum</code>,
        <code>Assignment</code>, <code>set</code>, <code>set_null</code></td></tr>
<tr><td><code>sql/ddl.h</code></td><td>every schema statement emitter, <code>ColumnCollations</code></td></tr>
<tr><td><code>sql/dml.h</code></td>
    <td><code>capture</code>, <code>insert_statement</code>, <code>update_statement</code>,
        <code>delete_statement</code>, <code>identity_column</code></td></tr>
<tr><td><code>query/query.h</code></td>
    <td><code>Query</code>, <code>from</code>, <code>from_sql</code>,
        <code>rows_from_sql</code>, <code>execute_sql</code></td></tr>
<tr><td><code>query/plan.h</code></td><td><code>QueryPlan</code>, <code>Ordering</code>, <code>asc</code>, <code>desc</code></td></tr>
<tr><td><code>query/tracker.h</code></td><td><code>ChangeTracker</code>, <code>EntityState</code></td></tr>
<tr><td><code>query/materialise.h</code></td>
    <td><code>read_column</code>, <code>materialise</code>, <code>materialise_into</code>,
        <code>materialise_by_name</code></td></tr>
<tr><td><code>context/context.h</code></td><td><code>Context</code>, <code>Transaction</code></td></tr>
<tr><td><code>context/pool.h</code></td><td><code>ConnectionPool</code>, <code>PoolOptions</code>, <code>ConnectionFactory</code></td></tr>
<tr><td><code>schema/snapshot.h</code></td>
    <td><code>SchemaSnapshot</code>, <code>read_schema</code>, the <code>Snapshot*</code>
        structs, the <code>comparable_*</code> folds</td></tr>
<tr><td><code>schema/differ.h</code></td>
    <td><code>diff_schema</code>, <code>SchemaDiff</code>, <code>SchemaOperation</code>,
        <code>OperationKind</code>, <code>Severity</code>, <code>DiffOptions</code>,
        <code>creation_order</code></td></tr>
<tr><td><code>schema/manage.h</code></td>
    <td><code>ensure_schema</code>, <code>verify_schema</code>, <code>EnsureResult</code>,
        <code>meta_table</code>, <code>recorded_fingerprint</code></td></tr>
<tr><td><code>schema/migrate.h</code></td>
    <td><code>Migration</code>, <code>migrate</code>, <code>MigrateOptions</code>,
        <code>MigrateResult</code>, <code>AppliedMigration</code>,
        <code>applied_migrations</code>, <code>pending_migrations</code>,
        <code>missing_migrations</code>, <code>migration_checksum</code></td></tr>
<tr><td><code>scaffold/emit.h</code></td>
    <td><code>scaffold::emit</code>, <code>scaffold::Options</code>,
        <code>scaffold::entity_name</code>, <code>scaffold::identifier</code>,
        <code>scaffold::cpp_type</code></td></tr>
<tr><td><code>driver/driver.h</code></td><td><code>driver::Connection</code>, <code>driver::Statement</code></td></tr>
<tr><td><code>sqlite.h</code> / <code>mysql.h</code> / <code>mariadb.h</code></td>
    <td>the connection factories and their options</td></tr>
</tbody>
</table>
</div>

<h2 id="index">Symbol index</h2>

<div class="table-wrap">
<table>
<thead><tr><th>Symbol</th><th>Kind</th><th>Explained in</th></tr></thead>
<tbody>
<tr><td><code>add_column_sql</code></td><td>function</td><td><a href="#/ddl">DDL generation</a></td></tr>
<tr><td><code>AppliedMigration</code></td><td>struct</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>applied_migrations</code></td><td>function</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>asc</code> / <code>desc</code></td><td>function</td><td><a href="#/queries">Queries</a></td></tr>
<tr><td><code>Blob</code></td><td>alias</td><td><a href="#/values">Value</a></td></tr>
<tr><td><code>capture</code></td><td>function</td><td><a href="#/dml">DML generation</a></td></tr>
<tr><td><code>ChangeTracker</code></td><td>class</td><td><a href="#/tracking">Change tracking</a></td></tr>
<tr><td><code>check_violation</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>col</code></td><td>function</td><td><a href="#/predicates">Predicates</a></td></tr>
<tr><td><code>Collations</code></td><td>class</td><td><a href="#/collations">Collations</a></td></tr>
<tr><td><code>collation_problem</code></td><td>function</td><td><a href="#/dialects">Identifiers</a></td></tr>
<tr><td><code>Column</code></td><td>struct</td><td><a href="#/model-api">Model reference</a></td></tr>
<tr><td><code>ColumnBuilder</code></td><td>class</td><td><a href="#/columns">ColumnBuilder</a></td></tr>
<tr><td><code>ColumnCollations</code></td><td>class</td><td><a href="#/ddl">DDL generation</a></td></tr>
<tr><td><code>ColumnType</code></td><td>enum</td><td><a href="#/types">Column types</a></td></tr>
<tr><td><code>column_definition_sql</code></td><td>function</td><td><a href="#/ddl">DDL generation</a></td></tr>
<tr><td><code>column_type_sql</code></td><td>function</td><td><a href="#/ddl">DDL generation</a></td></tr>
<tr><td><code>Comparand</code></td><td>concept</td><td><a href="#/predicates">Predicates</a></td></tr>
<tr><td><code>comparable_action</code></td><td>function</td><td><a href="#/diff">The differ</a></td></tr>
<tr><td><code>comparable_collation</code></td><td>function</td><td><a href="#/diff">The differ</a></td></tr>
<tr><td><code>comparable_type</code></td><td>function</td><td><a href="#/diff">The differ</a></td></tr>
<tr><td><code>connection_error</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>ConnectionPool</code></td><td>class</td><td><a href="#/pool">ConnectionPool</a></td></tr>
<tr><td><code>constraint_violation</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>Context</code></td><td>class</td><td><a href="#/context">Context</a></td></tr>
<tr><td><code>create_index_sql</code></td><td>function</td><td><a href="#/ddl">DDL generation</a></td></tr>
<tr><td><code>create_table_sql</code></td><td>function</td><td><a href="#/ddl">DDL generation</a></td></tr>
<tr><td><code>creation_order</code></td><td>function</td><td><a href="#/diff">The differ</a></td></tr>
<tr><td><code>database_error</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>date</code></td><td>alias</td><td><a href="#/values">Value</a></td></tr>
<tr><td><code>deadlock</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>delete_statement</code></td><td>function</td><td><a href="#/dml">DML generation</a></td></tr>
<tr><td><code>Dialect</code></td><td>enum</td><td><a href="#/dialects">Dialects</a></td></tr>
<tr><td><code>diff_schema</code></td><td>function</td><td><a href="#/diff">The differ</a></td></tr>
<tr><td><code>DiffOptions</code></td><td>struct</td><td><a href="#/ensure">Ensuring</a></td></tr>
<tr><td><code>DirectoryListing</code></td><td>struct</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>DirectoryOptions</code> / <code>FileHash</code></td><td>struct / enum</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>emit_expr</code></td><td>function</td><td><a href="#/predicates">Predicates</a></td></tr>
<tr><td><code>ensure_schema</code></td><td>function</td><td><a href="#/ensure">Ensuring</a></td></tr>
<tr><td><code>EnsureResult</code></td><td>struct</td><td><a href="#/ensure">Ensuring</a></td></tr>
<tr><td><code>Entity</code></td><td>trait</td><td><a href="#/entities">Entities</a></td></tr>
<tr><td><code>EntityBuilder</code></td><td>class</td><td><a href="#/entities">Entities</a></td></tr>
<tr><td><code>EntityState</code></td><td>enum</td><td><a href="#/tracking">Change tracking</a></td></tr>
<tr><td><code>error</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>foreign_key_violation</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>ForeignKey</code></td><td>struct</td><td><a href="#/relationships">Relationships</a></td></tr>
<tr><td><code>format_date</code> / <code>format_timestamp</code></td><td>function</td><td><a href="#/values">Value</a></td></tr>
<tr><td><code>from</code></td><td>function</td><td><a href="#/queries">Queries</a></td></tr>
<tr><td><code>identifier_problem</code></td><td>function</td><td><a href="#/dialects">Identifiers</a></td></tr>
<tr><td><code>identity_column</code></td><td>function</td><td><a href="#/dml">DML generation</a></td></tr>
<tr><td><code>implicit_unique_index_name</code></td><td>function</td><td><a href="#/ddl">DDL generation</a></td></tr>
<tr><td><code>in</code> / <code>not_in</code></td><td>function</td><td><a href="#/predicates">Predicates</a></td></tr>
<tr><td><code>Index</code></td><td>struct</td><td><a href="#/model-api">Model reference</a></td></tr>
<tr><td><code>insert_statement</code></td><td>function</td><td><a href="#/dml">DML generation</a></td></tr>
<tr><td><code>integer_width</code></td><td>function</td><td><a href="#/types">Column types</a></td></tr>
<tr><td><code>is_integer</code> / <code>is_unsigned</code></td><td>function</td><td><a href="#/types">Column types</a></td></tr>
<tr><td><code>is_mysql_family</code></td><td>function</td><td><a href="#/dialects">Dialects</a></td></tr>
<tr><td><code>is_null</code> / <code>is_not_null</code></td><td>function</td><td><a href="#/predicates">Predicates</a></td></tr>
<tr><td><code>like</code></td><td>function</td><td><a href="#/predicates">Predicates</a></td></tr>
<tr><td><code>list_migration_directory</code></td><td>function</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>list_tables</code></td><td>function</td><td><a href="#/snapshot">Reading a live schema</a></td></tr>
<tr><td><code>mariadb</code> / <code>mysql</code> / <code>sqlite</code></td><td>factory</td><td><a href="#/connecting">Connecting</a></td></tr>
<tr><td><code>materialise</code></td><td>function</td><td><a href="#/dml">DML generation</a></td></tr>
<tr><td><code>max_varchar_length</code> and friends</td><td>constant</td><td><a href="#/types">Column types</a></td></tr>
<tr><td><code>MemberKey</code></td><td>struct</td><td><a href="#/model-api">Model reference</a></td></tr>
<tr><td><code>meta_table</code></td><td>constant</td><td><a href="#/ensure">Ensuring</a></td></tr>
<tr><td><code>migrate</code></td><td>function</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>Migration</code></td><td>struct</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>migration_checksum</code></td><td>function</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>migration_error</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>migrations_from_directory</code></td><td>function</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>missing_migrations</code></td><td>function</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>Model</code></td><td>class</td><td><a href="#/model-api">Model reference</a></td></tr>
<tr><td><code>modify_column_sql</code></td><td>function</td><td><a href="#/ddl">DDL generation</a></td></tr>
<tr><td><code>MySqlOptions</code> / <code>MariaDbOptions</code></td><td>struct</td><td><a href="#/connecting">Connecting</a></td></tr>
<tr><td><code>not_null_violation</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>OperationKind</code></td><td>enum</td><td><a href="#/diff">The differ</a></td></tr>
<tr><td><code>Ordering</code></td><td>struct</td><td><a href="#/queries">Queries</a></td></tr>
<tr><td><code>parse_date</code> / <code>parse_timestamp</code></td><td>function</td><td><a href="#/values">Value</a></td></tr>
<tr><td><code>parse_server_version</code></td><td>function</td><td><a href="#/dialects">Dialects</a></td></tr>
<tr><td><code>pending_migrations</code></td><td>function</td><td><a href="#/migrations">Migrations</a></td></tr>
<tr><td><code>PoolOptions</code></td><td>struct</td><td><a href="#/pool">ConnectionPool</a></td></tr>
<tr><td><code>Predicate</code></td><td>class</td><td><a href="#/predicates">Predicates</a></td></tr>
<tr><td><code>Query</code></td><td>class</td><td><a href="#/queries">Queries</a></td></tr>
<tr><td><code>query_build_error</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>query_error</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>QueryPlan</code></td><td>class</td><td><a href="#/queries">Queries</a></td></tr>
<tr><td><code>quote_identifier</code></td><td>function</td><td><a href="#/dialects">Identifiers</a></td></tr>
<tr><td><code>read_column</code></td><td>function</td><td><a href="#/dml">DML generation</a></td></tr>
<tr><td><code>read_schema</code></td><td>function</td><td><a href="#/snapshot">Reading a live schema</a></td></tr>
<tr><td><code>recorded_fingerprint</code></td><td>function</td><td><a href="#/ensure">Ensuring</a></td></tr>
<tr><td><code>ReferentialAction</code></td><td>enum</td><td><a href="#/types">Column types</a></td></tr>
<tr><td><code>retire_table</code></td><td>function</td><td><a href="#/ensure">Ensuring</a></td></tr>
<tr><td><code>scaffold::emit</code></td><td>function</td><td><a href="#/scaffolding">Scaffolding</a></td></tr>
<tr><td><code>SchemaDiff</code></td><td>struct</td><td><a href="#/diff">The differ</a></td></tr>
<tr><td><code>schema_error</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>SchemaOperation</code></td><td>struct</td><td><a href="#/diff">The differ</a></td></tr>
<tr><td><code>SchemaSnapshot</code></td><td>struct</td><td><a href="#/snapshot">Reading a live schema</a></td></tr>
<tr><td><code>ServerVersion</code></td><td>struct</td><td><a href="#/dialects">Dialects</a></td></tr>
<tr><td><code>Severity</code></td><td>enum</td><td><a href="#/diff">The differ</a></td></tr>
<tr><td><code>SqlFragment</code></td><td>struct</td><td><a href="#/queries">Queries</a></td></tr>
<tr><td><code>SqliteOptions</code></td><td>struct</td><td><a href="#/connecting">Connecting</a></td></tr>
<tr><td><code>Storable</code></td><td>concept</td><td><a href="#/converters">ValueConverter</a></td></tr>
<tr><td><code>Table</code></td><td>struct</td><td><a href="#/model-api">Model reference</a></td></tr>
<tr><td><code>timestamp</code></td><td>alias</td><td><a href="#/values">Value</a></td></tr>
<tr><td><code>Transaction</code></td><td>class</td><td><a href="#/context">Context</a></td></tr>
<tr><td><code>unique_violation</code></td><td>exception</td><td><a href="#/errors">Errors</a></td></tr>
<tr><td><code>update_statement</code></td><td>function</td><td><a href="#/dml">DML generation</a></td></tr>
<tr><td><code>uses_inline_identity_key</code></td><td>function</td><td><a href="#/ddl">DDL generation</a></td></tr>
<tr><td><code>Value</code></td><td>class</td><td><a href="#/values">Value</a></td></tr>
<tr><td><code>ValueConverter</code></td><td>trait</td><td><a href="#/converters">ValueConverter</a></td></tr>
<tr><td><code>verify_schema</code></td><td>function</td><td><a href="#/ensure">Ensuring</a></td></tr>
<tr><td><code>version</code></td><td>function</td><td><a href="#/dialects">Dialects</a></td></tr>
</tbody>
</table>
</div>
`
});
