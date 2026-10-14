window.SCHEMATA_DOCS = window.SCHEMATA_DOCS || [];

/* ===================================================================== *
 * Schema management
 * ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'ensure',
  category: 'Schema management',
  title: 'Ensuring and verifying',
  summary: 'ensure_schema() builds and heals; verify_schema() attests. What each costs, what each refuses, and where to put them.',
  keywords: ['ensure_schema', 'verify_schema', 'EnsureResult', 'DiffOptions', 'fingerprint',
             'skipped_by_fingerprint', 'allow_destructive', 'drop_extra_tables', 'retire_table',
             'ignore_fingerprint', 'self-healing', 'drift', 'startup', 'meta_table',
             'recorded_fingerprint', 'atomicity', 'reorder_columns', 'column order'],
  body: String.raw`
<h2 id="two">Two functions, two jobs</h2>

<div class="grid-cards">
  <a class="card" href="#/ensure/ensure">
    <h4>ensure_schema()</h4>
    <p>Build and heal. Applies additive and widening changes; refuses destructive ones unless
       you opt in for that call.</p>
  </a>
  <a class="card" href="#/ensure/verify">
    <h4>verify_schema()</h4>
    <p>Attest only. Reads the live schema every time and changes nothing. A deploy gate or a
       startup assertion.</p>
  </a>
</div>

<h2 id="ensure">ensure_schema()</h2>

<div class="api">
  <div class="api-sig">EnsureResult ensure_schema(driver::Connection&amp; connection,
                           const Model&amp;        model,
                           const DiffOptions&amp;  options = {});

<span class="tok-comment">// Or from a Context, with both already in hand:</span>
EnsureResult Context::ensure_schema(const DiffOptions&amp; options = {});</div>
  <div class="api-body">
    <p>Brings the database in line with the model. Additive and widening operations are
    applied; destructive ones are refused with a <code>schema_error</code> naming <em>every
    one of them</em>, unless <code>allow_destructive</code> is set for that call.</p>
    <p><strong>Nothing is applied when the diff is refused.</strong> It is all or nothing,
    not best effort. <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">const</span> <span class="tok-key">auto</span> result = db.ensure_schema();

<span class="tok-key">if</span> (result.skipped_by_fingerprint) {
    std::println(<span class="tok-str">"schema already aligned to this model"</span>);
} <span class="tok-key">else</span> {
    std::println(<span class="tok-str">"{} statement(s) applied"</span>, result.applied);
}</code></pre>

<h3 id="result">EnsureResult</h3>

<div class="api">
  <div class="api-sig">struct schemata::EnsureResult {
    SchemaDiff  diff;                    <span class="tok-comment">// the differences found; empty when it matched</span>
    std::size_t applied = 0;             <span class="tok-comment">// statements actually executed</span>
    bool        skipped_by_fingerprint = false;
    std::string backup_schema;           <span class="tok-comment">// the copy made first; empty for none</span>
};</div>
  <div class="api-body">
    <p>There is no <code>refused</code> count, because a refusal is not a partial outcome: a
    destructive operation that was not opted into throws.</p>
  </div>
</div>

<h2 id="fingerprint">The startup cost</h2>

<p>The model's fingerprint is recorded in <code>__schemata_meta</code>. When it still
matches, <strong>the live schema is not read at all</strong> and the call costs one query.
That is what makes it reasonable to leave <code>ensure_schema()</code> on in production
rather than something to reason about disabling.</p>

<div class="api">
  <div class="api-sig">inline constexpr std::string_view schemata::meta_table = "__schemata_meta";

[[nodiscard]] std::string recorded_fingerprint(driver::Connection&amp; connection);
[[nodiscard]] std::string Model::fingerprint(Dialect dialect) const;</div>
  <div class="api-body">
    <p>Sixteen hex digits of FNV-1a over everything in the model that reaches the database:
    every table and column name, type, nullability, key and identity flags, uniqueness,
    lengths, fixed length, precision, scale, allowed values, the on-update flag, the collation
    alias, the default; every index and foreign key; and the collation alias table.</p>
    <p>It excludes anything that does not reach the database, such as navigations. Some
    properties are hashed only on the engines that emit them: <code>strict()</code> on
    SQLite, the tables' default collation on the MySQL family, and an alias mapping on the
    engine it names. On SQLite a column's type is hashed as the storage it is given &mdash;
    one integer type per signedness whatever its width, <code>real32</code> as
    <code>real</code>, a date as a timestamp &mdash; and a timestamp's precision and a
    blob's length and padding are not hashed at all. <code>ensure_schema()</code> passes the
    connection's own dialect, so a change to one of those that the engine cannot see costs
    it no read. Every other property is hashed on every engine.</p>
  </div>
</div>

<div class="warn">
  <span class="note-title">The fingerprint records which model, not which database</span>
  <p>It cannot know that something <em>else</em> has changed the database since. So the fast
  path will happily skip a run that would have healed real drift. Set
  <code>ignore_fingerprint</code> when healing out-of-band changes is the point &mdash; and
  note that <code>verify_schema()</code> always reads, so it is unaffected.</p>
</div>

<h2 id="options">DiffOptions</h2>

<div class="api">
  <div class="api-sig">struct schemata::DiffOptions {
    bool            allow_destructive    = false;
    bool            drop_extra_tables    = false;
    bool            ignore_fingerprint   = false;
    bool            reorder_columns      = false;
    int             lock_timeout_seconds = 30;
    SchemaBindings  schema_bindings;
    std::string     schema;
    std::string     backup_schema;        <span class="tok-comment">// MySQL, MariaDB</span>
    bool            backup = false;       <span class="tok-comment">// MySQL, MariaDB</span>
    ValidateOptions validation;
};</div>
  <div class="api-body">
    <ul>
      <li><strong><code>allow_destructive</code></strong> &mdash; permits operations
          classified destructive. Deliberately <em>per-run</em> rather than per-context:
          dropping a column is the sort of thing that should be decided at the moment it
          happens, not configured once and forgotten.</li>
      <li><strong><code>drop_extra_tables</code></strong> &mdash; propose dropping tables
          that exist in the database but not in the model. Off by default, because a database
          routinely holds tables that are none of Schemata's business: other applications,
          other tools, migration leftovers. Tables caught in a reference cycle with each other
          have no order to drop in, so the cycle is broken first: the MySQL family drops the
          foreign keys between them, and SQLite drops them with foreign key enforcement
          suspended. To drop one table and no other, retire it on the model instead:
          <code>model.retire_table("legacy_notes")</code> has a run drop it wherever it is
          still there, under <code>allow_destructive</code>, after any key a kept table holds
          onto it; a key from a table the model does not declare refuses the run first.</li>
      <li><strong><code>ignore_fingerprint</code></strong> &mdash; read the live schema even
          when the recorded fingerprint matches.</li>
      <li><strong><code>reorder_columns</code></strong> &mdash; move columns already in a
          table into the order the model declares them, where that takes rebuilding the
          table. A new column always goes in at its place in the model on MySQL and MariaDB
          (<code>ADD COLUMN ... AFTER</code>, or <code>FIRST</code>), without copying the
          table; SQLite adds it last. Columns already there in another order are a notice in
          <code>SchemaDiff::notices</code>, never drift, so <code>verify_schema()</code> passes.
          MariaDB moves them in place unasked (<code>ALGORITHM=INSTANT</code>) on the first run
          that reads the schema, and leaves a notice where it would have to copy the table.
          A move redefines the column from its live definition, so a default, a COMMENT or
          INVISIBLE that the model does not say is kept. MySQL and SQLite rebuild the table to
          move a column, so they do it only with this option set. A run with it set reads the
          live schema even when the fingerprint matches. Set it for the run that should move
          the columns, not for every start.</li>
      <li><strong><code>backup_schema</code></strong>, <strong><code>backup</code></strong>
          &mdash; copy the schema into a new one before a run whose diff destroys something:
          into the schema named, or with <code>backup</code> one named
          <code>&lt;schema&gt;__bk_&lt;yyyymmdd&gt;_&lt;hhmmss&gt;</code> after the UTC time.
          Made inside the schema lock, before the run's first statement, from one consistent
          snapshot read without locking the live tables; it holds each base table's columns,
          indexes, CHECKs and rows, and not its foreign keys, triggers or AUTO_INCREMENT
          counter. <code>EnsureResult::backup_schema</code> names it. <code>copy_schema(db,
          from, to)</code> makes the same copy on its own. A MyISAM, Aria, MEMORY or ARCHIVE
          table has no snapshot; a table of any other engine is refused, every one &mdash;
          MERGE, FEDERATED, BLACKHOLE, RocksDB, TokuDB, S3, ColumnStore. An ENUM's error
          value (<code>''</code>, index 0) is copied, its row written without strict mode and
          held to one warning per error value. Rows written between the snapshot and the
          destructive statement are in neither the copy nor the altered table. The copy is
          one transaction, and a connection lost mid-copy leaves the part made, to drop by
          hand.</li>
      <li><strong><code>validation</code></strong> &mdash; design rules to hold the model to
          besides the ones every run applies: <code>unique_columns_not_null</code>, refusing a
          nullable column in a unique key, and <code>foreign_keys_indexed</code>, refusing a
          foreign key no index of the model's leads with. Off by default. Give
          <code>verify_schema()</code> the same, as its last argument.</li>
    </ul>
  </div>
</div>

<h2 id="atomicity">Atomicity</h2>

<div class="table-wrap">
<table>
<thead><tr><th>Engine</th><th>What happens on a failure partway</th></tr></thead>
<tbody>
<tr><td>SQLite</td>
    <td>The whole diff runs inside a transaction, so <strong>nothing is left
        half-applied</strong>.</td></tr>
<tr><td>MySQL, MariaDB</td>
    <td>It cannot be: DDL there causes an implicit commit. Statements land one at a time and
        a failure partway leaves the earlier ones in place.</td></tr>
</tbody>
</table>
</div>

<p>On both, the fingerprint is only recorded <em>once every statement has succeeded</em>, so
the next run re-reads the live schema and finishes the job.</p>

<h2 id="verify">verify_schema()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] SchemaDiff verify_schema(driver::Connection&amp;, const Model&amp;,
                                  const SchemaBindings&amp;  bindings   = {},
                                  std::string_view       schema     = {},
                                  const ValidateOptions&amp; validation = {});
[[nodiscard]] SchemaDiff Context::verify_schema(bindings = {}, schema = {},
                                                validation = {}) const;</div>
  <div class="api-body">
    <p>Reports drift without changing anything. <strong>Always reads the live schema</strong>
    &mdash; there is no fingerprint shortcut, because the point of attestation is to check
    the database rather than to trust a hash that says it was checked before.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">const</span> <span class="tok-key">auto</span> drift = schemata::verify_schema(*connection, model);

<span class="tok-key">if</span> (!drift.empty()) {
    std::fputs(drift.report().c_str(), stderr);
    <span class="tok-key">return</span> <span class="tok-num">1</span>;                <span class="tok-comment">// fail the deploy</span>
}</code></pre>

<h2 id="startup">Where to put them</h2>

<p>The usual shape of a startup is both, in order: <a href="#/migrations">migrations</a>
first for the steps only a person could know about, then <code>ensure_schema()</code> to
build and heal the rest.</p>

<pre><code data-lang="cpp"><span class="tok-key">int</span> main() {
    <span class="tok-key">auto</span>       connection = schemata::sqlite(<span class="tok-str">"app.db"</span>);
    <span class="tok-key">const</span> <span class="tok-key">auto</span> model      = build_model();

    <span class="tok-comment">// 1. Refuse to start on a model that cannot be expressed here.</span>
    <span class="tok-key">for</span> (<span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; problem : model.validate(connection-&gt;dialect())) {
        std::println(stderr, <span class="tok-str">"model: {}"</span>, problem);
        <span class="tok-key">return</span> <span class="tok-num">1</span>;
    }

    <span class="tok-comment">// 2. The steps a differ could never work out.</span>
    schemata::migrate(*connection, migrations());

    <span class="tok-comment">// 3. Build and heal everything else.</span>
    schemata::ensure_schema(*connection, model);

    run(*connection, model);
}</code></pre>

<div class="tip">
  <span class="note-title">In production, prefer verify to ensure</span>
  <p>Have the deploy pipeline run <code>ensure_schema()</code> once, deliberately, and have
  the application call <code>verify_schema()</code> and refuse to start on drift. That way a
  schema change is a step someone took rather than something that happened during a rolling
  restart.</p>
</div>

<h2 id="destructive">When a destructive operation is refused</h2>

<pre><code data-lang="cpp"><span class="tok-key">try</span> {
    db.ensure_schema();
} <span class="tok-key">catch</span> (<span class="tok-key">const</span> schemata::schema_error&amp; e) {
    std::println(stderr, <span class="tok-str">"{}"</span>, e.what());

    <span class="tok-comment">// Look at exactly what it wanted to do before allowing any of it.</span>
    <span class="tok-key">const</span> <span class="tok-key">auto</span> drift = db.verify_schema();
    <span class="tok-key">for</span> (<span class="tok-key">const</span> schemata::SchemaOperation* op : drift.destructive()) {
        std::println(stderr, <span class="tok-str">"  {}"</span>, op-&gt;description);
    }
}</code></pre>

<p>If the change really is intended, opt in for that one call:</p>

<pre><code data-lang="cpp">schemata::DiffOptions options;
options.allow_destructive = <span class="tok-key">true</span>;
db.ensure_schema(options);</code></pre>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'diff',
  category: 'Schema management',
  title: 'The differ',
  summary: 'SchemaDiff, the operation kinds, how severity is classified, and the two failure modes the whole design is arranged around.',
  keywords: ['diff_schema', 'SchemaDiff', 'SchemaOperation', 'OperationKind', 'Severity',
             'additive', 'widening', 'destructive', 'report', 'statements', 'phantom drift',
             'creation_order', 'rebuild_table', 'comparable_type', 'comparable_action',
             'defaults', 'notices', 'reorder_columns', 'column order', 'AFTER', 'FIRST'],
  body: String.raw`
<h2 id="failure-modes">Two ways a differ can fail you</h2>

<div class="grid-cards">
  <a class="card" href="#/diff/phantom">
    <h4>Phantom drift</h4>
    <p>Proposing a change to a database that already matches. Every run wants to alter the
       same column; nobody can tell a real change from noise any more.</p>
  </a>
  <a class="card" href="#/diff/silent">
    <h4>Silent destruction</h4>
    <p>Emitting a statement that discards something the model does not know about. A
       collation, a trigger, an identity sequence.</p>
  </a>
</div>

<p>Almost every decision in the differ is arranged around one of those two.</p>

<h2 id="diff-schema">diff_schema()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] SchemaDiff diff_schema(const Model&amp;          desired,
                                     const SchemaSnapshot&amp; actual,
                                     Dialect               dialect,
                                     const DiffOptions&amp;    options = {});</div>
  <div class="api-body">
    <p>The one engine behind <code>ensure_schema()</code>, <code>verify_schema()</code> and
    the migration generator. It takes a snapshot rather than a connection, so every
    comparison rule is testable against a fixture with no database present.</p>
  </div>
</div>

<h2 id="operations">SchemaOperation</h2>

<div class="api">
  <div class="api-sig">struct schemata::SchemaOperation {
    OperationKind            kind;
    Severity                 severity;
    std::string              table;
    std::string              object;        <span class="tok-comment">// column/index/constraint; empty for table-level</span>
    std::vector&lt;std::string&gt; statements;    <span class="tok-comment">// in order</span>
    std::string              description;   <span class="tok-comment">// fit for a drift report</span>
};</div>
  <div class="api-body">
    <p><code>statements</code> is usually one. A table rebuild is many, and creating a table
    carries its indexes alongside it so <strong>the two can never be applied apart</strong>.</p>
  </div>
</div>

<h3 id="kinds">OperationKind</h3>

<div class="table-wrap">
<table>
<thead><tr><th>Kind</th><th>Typical severity</th></tr></thead>
<tbody>
<tr><td><code>create_table</code></td><td>additive</td></tr>
<tr><td><code>drop_table</code></td><td>destructive</td></tr>
<tr><td><code>add_column</code></td><td>additive</td></tr>
<tr><td><code>drop_column</code></td><td>destructive</td></tr>
<tr><td><code>alter_column</code></td><td>widening or destructive, by what changed</td></tr>
<tr><td><code>create_index</code></td><td>additive, or destructive if unique</td></tr>
<tr><td><code>drop_index</code></td><td>destructive</td></tr>
<tr><td><code>add_foreign_key</code></td><td>destructive &mdash; existing rows may violate it</td></tr>
<tr><td><code>drop_foreign_key</code></td><td>destructive</td></tr>
<tr><td><code>rebuild_table</code></td><td>by what the rebuild is for &mdash; SQLite's answer to <code>MODIFY COLUMN</code></td></tr>
<tr><td><code>reorder_columns</code></td><td>widening &mdash; columns moved into the model's order, MySQL family only</td></tr>
</tbody>
</table>
</div>

<h2 id="severity">Severity</h2>

<div class="api">
  <div class="api-sig">enum class schemata::Severity { additive, widening, destructive };</div>
  <div class="api-body">
    <ul>
      <li><strong><code>additive</code></strong> &mdash; creates something that was not there.
          Nothing can be lost.</li>
      <li><strong><code>widening</code></strong> &mdash; relaxes a constraint: making a column
          nullable, lengthening a string, widening an integer. Existing rows stay valid.</li>
      <li><strong><code>destructive</code></strong> &mdash; can lose data or structure:
          dropping a column or table, narrowing a type, changing a collation, adding a
          constraint existing rows might violate.</li>
    </ul>
    <p>The safety rail rests entirely on this classification.</p>
  </div>
</div>

<h2 id="schemadiff">SchemaDiff</h2>

<div class="api">
  <div class="api-sig">struct schemata::SchemaDiff {
    std::vector&lt;SchemaOperation&gt; operations;
    std::vector&lt;std::string&gt;     notices;     <span class="tok-comment">// not drift: columns out of order</span>

    bool empty() const noexcept;                 <span class="tok-comment">// no operation; notices do not count</span>
    bool has_destructive() const noexcept;
    std::vector&lt;const SchemaOperation*&gt; destructive() const;
    std::vector&lt;std::string&gt;            statements() const;   <span class="tok-comment">// in application order</span>
    std::string                         report() const;
};</div>
  <div class="api-body">
    <p><code>report()</code> gives a human-readable account of the drift, which is what you
    want out of <code>verify_schema()</code>. <code>statements()</code> gives the SQL, which
    is what you want when generating a migration.</p>
    <p><code>notices</code> lists what differs and is not drift: a table whose columns are in
    another order than the model declares them, which this run leaves as they are.
    <code>report()</code> lists them after the operations.</p>
  </div>
</div>

<h3 id="column-order">Column order</h3>

<p>The model's declaration order is the order wanted. On MySQL and MariaDB a new column is
added at its place, <code>ADD COLUMN ... AFTER</code> the model column before it or
<code>FIRST</code>, and both servers do that without copying the table. MariaDB is the
exception on a table holding a generated column, where the column goes last. SQLite cannot
place a column and adds it last.</p>

<p>Columns already there in another order, such as one an earlier release added last, are a
notice. MariaDB moves them unasked in one <code>MODIFY COLUMN ... AFTER</code> per table at
<code>ALGORITHM=INSTANT</code>. Where it would have to copy the table it refuses, and
<code>ensure_schema()</code> keeps the refusal as a notice and goes on. MySQL and SQLite
rebuild the table to move a column, so they do it only under
<code>DiffOptions::reorder_columns</code>. Only the columns that have to move are moved: the
longest run of columns already in model order stays put.</p>

<pre><code data-lang="cpp"><span class="tok-key">const</span> <span class="tok-key">auto</span> drift = schemata::verify_schema(*connection, model);

std::println(<span class="tok-str">"{} operation(s), {} destructive"</span>,
             drift.operations.size(), drift.destructive().size());

<span class="tok-comment">// Turn drift into a migration you can review and check in:</span>
schemata::Migration m{.id = <span class="tok-str">"0007_align"</span>, .description = <span class="tok-str">"generated from drift"</span>};
m.statements = drift.statements();</code></pre>

<h2 id="phantom">What is deliberately not compared</h2>

<h3 id="defaults">Column defaults</h3>

<div class="note">
  <span class="note-title">Read, emitted on CREATE, never a reason to alter</span>
  <p>Engines rewrite defaults on the way in &mdash; quoting them, reformatting them, resolving
  expressions &mdash; so a literal comparison reports drift on a database that matches. That
  is the exact failure that makes a differ untrustworthy, so defaults stay out of the
  comparison.</p>
</div>

<h3 id="folding">Distinctions the engine cannot make</h3>

<p>Both sides of every comparison go through the same fold first. Folding only the value read
back would trade one permanent drift for another, since a model that asks for the folded form
explicitly would then never match.</p>

<div class="api">
  <div class="api-sig">[[nodiscard]] ColumnType        comparable_type(ColumnType, Dialect);
[[nodiscard]] ReferentialAction comparable_action(ReferentialAction, Dialect);
[[nodiscard]] std::string       comparable_collation(std::string_view, Dialect);</div>
  <div class="api-body">
    <ul>
      <li><strong><code>comparable_type</code></strong> &mdash; SQLite stores affinities, not
          types. <code>BOOLEAN</code>, <code>INT</code> and <code>BIGINT</code> are
          indistinguishable once written, as are <code>TEXT</code>, <code>DATETIME</code> and
          <code>DATE</code>. Comparing Schemata's own <code>ColumnType</code> there would
          report drift forever on a database that is in fact correct.</li>
      <li><strong><code>comparable_action</code></strong> &mdash; InnoDB implements
          <code>RESTRICT</code> and <code>NO ACTION</code> identically, and the two servers do
          not even agree on what to call the result: for one constraint written the same way,
          MySQL reports <code>NO ACTION</code> and MariaDB reports <code>RESTRICT</code>.
          SQLite does distinguish them, so only the MySQL family is folded.</li>
      <li><strong><code>comparable_collation</code></strong> &mdash; collation names are
          case-insensitive on all three engines, so comparison folds case while emission stays
          verbatim. On SQLite, a column with no <code>COLLATE</code> clause <em>is</em>
          <code>BINARY</code>, so absent and <code>BINARY</code> must compare equal.
          What it deliberately does <em>not</em> do is relate one engine's names to another's
          &mdash; see <a href="#/collations">Collations</a>.</li>
      <li><strong>Names</strong> &mdash; every engine compares column, index and trigger names
          without regard to ASCII case, and so does the differ: a model that renames
          <code>name</code> to <code>Name</code> is not drift, where it used to be an
          <code>ADD COLUMN</code> every engine refuses as a duplicate. Table names fold the same
          way on SQLite, and under the server's own fold on a MySQL-family server with
          <code>lower_case_table_names</code> set &mdash; including the referenced table of a
          foreign key. The name the model spells is still the one emitted.</li>
    </ul>
  </div>
</div>

<h3 id="not-objects">Objects that are not separate objects</h3>

<ul>
  <li><strong>The primary key reported as an index.</strong> Both engines do that. Treating it
      as a separate index would make the differ drop and recreate the key on every run &mdash;
      <code>SnapshotIndex::primary</code> marks it.</li>
  <li><strong>Constraint-backed indexes.</strong> InnoDB creates an index for a foreign key
      whose columns are not already indexed and names it after the constraint; SQLite creates
      one for an inline <code>UNIQUE</code>. The model never declares these, the server refuses
      to drop them while the constraint stands, and diffing them would propose a destructive
      drop on <em>every run</em> &mdash; which makes <code>ensure_schema</code> refuse the
      whole diff, legitimate operations included. One exception, on the MySQL family: where
      the model's primary key or a declared index leads with a foreign key's columns, an index
      under the key's name is redundant &mdash; InnoDB removes its own once another covers the
      key, and a dump-restored schema keeps it as an ordinary <code>KEY</code>. Where the
      cover is already there it is dropped plainly, as a <em>widening</em>
      <code>drop_index</code> operation, and <code>verify_schema</code> reports it until it
      is gone. Where this run makes the cover there is no operation of its own: the
      <code>DROP INDEX</code> rides the statement that creates the declared index
      (<code>ALTER TABLE t ADD INDEX ..., DROP INDEX ...</code>) or moves the primary key,
      at that operation's severity. A query naming the index with <code>FORCE INDEX</code>
      or <code>USE INDEX</code> fails once it is gone.</li>
  <li><strong>Schemata's own bookkeeping tables</strong> and the engines' internal tables are
      excluded from every snapshot.</li>
</ul>

<h2 id="silent">What a rewrite carries forward</h2>

<p>A SQLite table rebuild drops the table and recreates it. Anything the model does not know
about goes with it unless the rebuild puts it back:</p>

<div class="table-wrap">
<table>
<thead><tr><th>Carried</th><th>Because</th></tr></thead>
<tbody>
<tr><td>Column collations</td>
    <td>A <code>MODIFY</code> that omits one resets the column to the table default, and a
        rebuild regenerates the table without it.</td></tr>
<tr><td>Triggers</td>
    <td>Dropping the table drops its triggers. Schemata does not model triggers and never
        diffs them; the snapshot keeps their <code>CREATE</code> text so the rebuild can put
        them back.</td></tr>
<tr><td><code>AUTOINCREMENT</code> high-water mark</td>
    <td><code>DROP TABLE</code> deletes the <code>sqlite_sequence</code> row with it. A
        rebuild that did not restore it would let the next insert reuse an id a deleted row
        once had &mdash; the one thing <code>AUTOINCREMENT</code> exists to prevent.</td></tr>
</tbody>
</table>
</div>

<div class="warn">
  <span class="note-title">Known divergence: an index's own collation</span>
  <p>SQLite lets an index declare a collation separate from the column's, and reports it
  through no pragma. A rebuild regenerates the index from the model and drops it &mdash; as it
  does a partial index's <code>WHERE</code> clause. Do not let Schemata rebuild a table whose
  indexes rely on either.</p>
</div>

<h2 id="ordering">creation_order()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::vector&lt;const Table*&gt;
creation_order(const Model&amp; model, std::vector&lt;std::string&gt;* cyclic);</div>
  <div class="api-body">
    <p>Orders tables so every foreign key's target is created first.</p>
    <p>A cycle cannot be ordered, so the names involved come back through
    <code>cyclic</code> &mdash; the caller then creates those tables without their foreign
    keys and adds the constraints afterwards.</p>
  </div>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'migrations',
  category: 'Schema management',
  title: 'Migrations',
  summary: 'For the changes a differ can never work out: renames and backfills. Ordering, checksums, locking, and why resuming is engine-specific.',
  keywords: ['Migration', 'migrate', 'MigrateOptions', 'MigrateResult', 'AppliedMigration',
             'checksum', 'pending_migrations', 'applied_migrations', 'dry_run',
             'allow_changed', 'allow_out_of_order', 'lock_timeout_seconds', 'rename',
             'backfill', 'idempotent', 'migrations_table', 'GET_LOCK',
             'migrations_from_directory', 'DirectoryOptions', 'FileHash', 'baseline',
             'list_migration_directory', 'DirectoryListing', 'superseded', 'known_ids',
             'refuse_missing', 'missing_migrations', 'MigrationRefusal', 'missing',
             'deleted migration'],
  body: String.raw`
<h2 id="why">What migrations are for</h2>

<p>A differ sees two schemas and no history. So a <strong>rename</strong> is indistinguishable
from a drop plus an add, and a <strong>backfill</strong> is invisible to it entirely. Those
are written by hand, run once, in a fixed order, and recorded.</p>

<p>Everything a differ <em>can</em> work out stays with <a href="#/ensure">ensure_schema()</a>
&mdash; which is why a migration here is plain SQL rather than a second schema definition.</p>

<h2 id="migration">Migration</h2>

<div class="api">
  <div class="api-sig">struct schemata::Migration {
    std::string              id;            <span class="tok-comment">// identity and order in one</span>
    std::string              description;   <span class="tok-comment">// for a log; not recorded</span>
    std::vector&lt;std::string&gt; statements;    <span class="tok-comment">// in order, one statement each</span>
};</div>
  <div class="api-body">
    <p><code>id</code> is sorted <strong>as text</strong>, so a numeric prefix is the usual
    shape: <code>"0001_initial"</code>, <code>"0002_split_display_name"</code>. It is recorded
    in the database, so <strong>it must not change once a migration has run anywhere</strong>.</p>
    <p>At most <code>max_migration_id_length</code> = <strong>190</strong> bytes. A longer id is
    accepted by SQLite and rejected outright by the MySQL family, which is a divergence worth
    catching before anything has run.</p>
    <p>Ids compare as bytes on every engine. On the MySQL family the key column is
    <code>VARBINARY(760)</code>, because a text column takes the database's collation, under
    which <code>0001_cafe</code> and <code>0001_caf&eacute;</code> are one row. A history table
    made by an earlier release, keyed on <code>VARCHAR(190)</code>, is converted by a one-time
    <code>ALTER TABLE</code> the next time <code>migrate()</code> runs, and no id already
    recorded is truncated.</p>
    <p>That conversion needs the <code>ALTER</code> privilege. A user without it &mdash; one
    allowed to create tables and write rows, which is all a data migration ever needed &mdash;
    keeps the old key and migrates exactly as before, hazard included: two ids the collation
    calls equal still collide. The first run by a user who may <code>ALTER</code> converts
    it.</p>
    <p>Two ids that differ only in case are refused, and so is a pending id that matches a
    recorded one except in case: that is almost always the migration that already ran, renamed
    since, and running it would apply it a second time.</p>
  </div>
</div>

<pre><code data-lang="cpp">std::vector&lt;schemata::Migration&gt; migrations() {
    <span class="tok-key">return</span> {
        {
            .id          = <span class="tok-str">"0001_split_display_name"</span>,
            .description = <span class="tok-str">"display_name becomes first_name + last_name"</span>,
            .statements  = {
                <span class="tok-str">"ALTER TABLE users ADD COLUMN first_name VARCHAR(64)"</span>,
                <span class="tok-str">"ALTER TABLE users ADD COLUMN last_name VARCHAR(64)"</span>,
                <span class="tok-str">"UPDATE users SET first_name = SUBSTR(display_name, 1, "</span>
                <span class="tok-str">"INSTR(display_name, ' ') - 1) WHERE first_name IS NULL"</span>,
            },
        },
    };
}</code></pre>

<div class="warn">
  <span class="note-title">One statement per string</span>
  <p>SQLite would run <code>"A; B"</code> as two statements and the MySQL family would reject
  it outright, so it is refused here instead &mdash; that divergence is exactly the kind this
  library exists to remove. It also keeps the recorded step count meaning what it says.</p>
</div>

<h2 id="migrate">migrate()</h2>

<div class="api">
  <div class="api-sig">MigrateResult migrate(driver::Connection&amp;              connection,
                      const std::vector&lt;Migration&gt;&amp;    migrations,
                      const MigrateOptions&amp;            options = {});

struct schemata::MigrateResult {
    std::vector&lt;std::string&gt; applied;      <span class="tok-comment">// ids, in the order they ran</span>
    std::size_t              statements;   <span class="tok-comment">// zero for a dry run</span>
};</div>
  <div class="api-body">
    <p>Applies every pending migration, in id order. A migration is marked complete only once
    all of its statements have run.</p>
  </div>
</div>

<h3 id="throws">What it refuses <span class="pill pill-throws">throws schema_error</span></h3>

<ul>
  <li>Two migrations sharing an id, or ids differing only in case.</li>
  <li>A migration that has already run with <strong>different statements</strong>.</li>
  <li>A new migration that sorts <strong>before</strong> one already applied.</li>
  <li>An id too long to record.</li>
  <li>A statement string holding more than one statement.</li>
  <li>Another process holding the lock.</li>
  <li>A failing statement &mdash; carrying the engine's own message.</li>
</ul>

<h2 id="options">MigrateOptions</h2>

<div class="api">
  <div class="api-sig">struct schemata::MigrateOptions {
    bool dry_run              = false;
    bool allow_changed        = false;
    bool allow_out_of_order   = false;
    int  lock_timeout_seconds = 30;
    bool refuse_missing       = false;
    std::vector&lt;std::string&gt; known_ids;
};</div>
  <div class="api-body">
    <p><strong><code>allow_changed</code></strong> &mdash; accepts a migration whose statements
    no longer hash to what was recorded. Off by default: a changed checksum means the database
    and the source have quietly diverged &mdash; the database holds what the migration
    <em>used to</em> say, and nothing will ever apply the difference. A migration that had
    stopped partway starts again from its first statement, because the recorded step count
    counted statements of a version that no longer exists.</p>
    <p><strong><code>allow_out_of_order</code></strong> &mdash; accepts a migration whose id
    sorts before one already run. Off by default. Two people branching at the same time is the
    ordinary way this happens: one writes <code>0005_add_index</code>, the other
    <code>0006_drop_column</code>, and whichever merges second would otherwise run out of order
    on a database the first has already changed &mdash; leaving a state a fresh build would
    never produce.</p>
    <p><strong><code>lock_timeout_seconds</code></strong> &mdash; how long to wait for another
    process that is already migrating. Zero fails immediately, which is what a deploy that
    would rather retry wants. <em>MySQL family only</em>: SQLite's lock is the database's own
    write lock, so how long a second process waits for it is the connection's
    <code>busy_timeout</code>.</p>
    <p><strong><code>refuse_missing</code></strong> &mdash; refuses a database that has
    recorded a migration nothing given names. Off by default, and off a recorded id the list
    leaves out is not looked at: that is what lets a baseline replace older migrations, and
    also what lets a migration file be deleted after it ran with nothing noticing. On, every
    row of the history table must be named by a migration in the list or by an id in
    <code>known_ids</code>; one that is neither raises <code>migration_history_error</code>
    with <code>kind() == MigrationRefusal::missing</code> and <code>id()</code> the lowest such
    id, before anything runs &mdash; in a dry run, in every pass of a phased startup, and for
    an empty list too. A database a newer build has migrated is refused as well. A recorded
    migration that stopped partway and is named by nothing is missing like any other, and the
    message says it never finished.</p>
    <p><strong><code>known_ids</code></strong> &mdash; recorded ids the caller vouches for
    though the list does not hold them: <code>DirectoryListing::superseded</code>, or the ids
    a list squashed by hand replaced. Read only with <code>refuse_missing</code>. Compared byte
    for byte, as the history is keyed: an id that differs only in case names nothing.</p>
  </div>
</div>

<h2 id="directory">From a directory of .sql files</h2>

<div class="api">
  <div class="api-sig">std::vector&lt;Migration&gt; schemata::migrations_from_directory(
    const std::filesystem::path&amp; directory, Dialect dialect,
    const DirectoryOptions&amp; options = {});

struct schemata::DirectoryOptions {
    std::string    note_directive;                       <span class="tok-comment">// "release": "-- release: 1.4.0" is the note</span>
    MigrationPhase default_phase = MigrationPhase::any;  <span class="tok-comment">// for a file that names none</span>
    FileHash       hash          = FileHash::schemata;   <span class="tok-comment">// or FileHash::fnv1a64</span>
    std::function&lt;std::string(std::string_view)&gt; hash_function;  <span class="tok-comment">// any other</span>
};</div>
  <div class="api-body">
    <p>Every <code>.sql</code> file in the directory named <code>^[0-9]+_[^.]+\.sql$</code>
    &mdash; <code>0004_seed_world_content.sql</code> &mdash; is a migration: the id is the name
    without <code>.sql</code>, the order its number. Other files are ignored; a
    <code>.sql</code> file named otherwise, two files of one number, and numbers that order the
    files otherwise than their ids sort as text are refused, naming the files.</p>
    <p>A leading block of <code>--</code> lines is the header: <code>-- phase: any |
    before_schema | after_columns | after_schema</code>, <code>-- baseline</code>, and the note directive the
    options name. Other lines are comments. Each <code>--</code> is followed by a space: MySQL
    and MariaDB do not read <code>--phase</code> as a comment, and such a line in a file from
    the newest baseline onward is refused, naming the file &mdash; on SQLite only a line
    spelling a directive; any other is a comment there. Only the newest
    <strong>baseline</strong> and the files after it are
    returned; <code>migrate()</code> accepts a list that leaves out what a database ran, and
    runs the baseline there as new, so write it to be harmless where its content is already
    there. A baseline is a <strong>new</strong> file, numbered after every file any database
    has run: one numbered lower is refused as out of order, the recorded ids anchoring the
    order, and an existing file turned into a baseline is refused as changed. Ids and
    origins are the file names' UTF-8 on every platform, byte for byte, not normalized: a
    name in NFD records another id than the same name in NFC.</p>
    <p>The content hash is of the file's bytes: Schemata's own FNV-1a by default,
    <code>FileHash::fnv1a64</code> for the standard FNV-1a 64 (sixteen lowercase hex digits) a
    history recorded by another loader may hold. A file is read again only to run, and refused
    with <code>migration_error</code> if it changed on disk since it was listed.</p>
  </div>
</div>

<h3 id="deleted-files">Noticing a deleted file</h3>

<div class="api">
  <div class="api-sig">struct schemata::DirectoryListing {
    std::vector&lt;Migration&gt;   migrations;  <span class="tok-comment">// what migrations_from_directory() returns</span>
    std::vector&lt;std::string&gt; superseded;  <span class="tok-comment">// ids of the files before the newest baseline</span>
};

[[nodiscard]] DirectoryListing schemata::list_migration_directory(
    const std::filesystem::path&amp; directory, Dialect dialect,
    const DirectoryOptions&amp; options = {});</div>
  <div class="api-body">
    <p>A migration file deleted after a database ran it is not noticed by default: a recorded
    id the list leaves out is also exactly what a baseline looks like. What tells the two apart
    is the file still being there, so <code>list_migration_directory()</code> returns the ids
    of the files the newest baseline replaced beside the list, to be passed as
    <code>MigrateOptions::known_ids</code>:</p>
<pre><code data-lang="cpp">const auto listing = schemata::list_migration_directory("db/world/data", db-&gt;dialect());
schemata::MigrateOptions options;
options.refuse_missing = true;
options.known_ids      = listing.superseded;
schemata::migrate(*db, listing.migrations, options);</code></pre>
    <p>A recorded id that no file in the directory names is then refused as
    <code>MigrationRefusal::missing</code>. <strong>A superseded file has to stay on
    disk</strong> for the check to pass: delete one and every database that ran it is refused.
    Under the check a directory is append-only, a baseline included.</p>
  </div>
</div>

<h2 id="locking">Only one process at a time</h2>

<div class="danger-note">
  <span class="note-title">Why the lock exists</span>
  <p>Without it, two replicas starting together both read an unfinished migration, both decide
  it has no progress, and both apply it. <strong>A backfill runs twice and the history looks
  perfectly clean afterwards.</strong></p>
  <p>The run takes a lock for its whole duration: <code>GET_LOCK()</code> on the MySQL family,
  the write lock an immediate transaction already holds on SQLite.</p>
</div>

<h2 id="atomicity">Resuming, and the window you have to close yourself</h2>

<div class="table-wrap">
<table>
<thead><tr><th>Engine</th><th>On failure</th></tr></thead>
<tbody>
<tr><td>SQLite</td>
    <td>The <strong>entire run</strong> is one transaction, so a failure anywhere leaves the
        database exactly as it started &mdash; history row included.</td></tr>
<tr><td>MySQL, MariaDB</td>
    <td>It cannot be: DDL causes an implicit commit. Progress is recorded after every
        statement, and a failed migration resumes from the statement after the last one
        <em>recorded</em>.</td></tr>
</tbody>
</table>
</div>

<div class="danger-note">
  <span class="note-title">Write MySQL-family migration statements so running one twice is harmless</span>
  <p>"Recorded" is not quite "succeeded". A process killed between executing a statement and
  recording it will run that statement a second time on the next attempt.</p>
  <p>There is no way to close that window from the client side: a statement and the record of
  it are two round trips, and DDL will not sit inside a transaction with them. So:
  <code>CREATE TABLE IF NOT EXISTS</code>, <code>INSERT &hellip; ON DUPLICATE KEY UPDATE</code>,
  an <code>UPDATE</code> with a guard in its <code>WHERE</code>.</p>
</div>

<h2 id="inspecting">Inspecting history</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::vector&lt;AppliedMigration&gt;
applied_migrations(driver::Connection&amp; connection);

[[nodiscard]] std::vector&lt;std::string&gt;
pending_migrations(driver::Connection&amp;, const std::vector&lt;Migration&gt;&amp;);

[[nodiscard]] std::vector&lt;AppliedMigration&gt;
missing_migrations(driver::Connection&amp;, const std::vector&lt;Migration&gt;&amp;,
                   const std::vector&lt;std::string&gt;&amp; known_ids = {},
                   std::string_view schema = {});

[[nodiscard]] std::string migration_checksum(const Migration&amp;);

inline constexpr std::string_view migrations_table = "__schemata_migrations";</div>
  <div class="api-body">
    <p><code>applied_migrations()</code> returns an empty list when the history table does not
    exist yet, which is simply the state before the first migration has ever run.</p>
    <p><code>pending_migrations()</code> returns <em>ids</em> rather than pointers, so the
    commonest way to call it &mdash; passing a list built on the spot &mdash; cannot hand back
    references to a vector that has already gone. A migration that died partway is pending: it
    still has statements left.</p>
    <p><code>missing_migrations()</code> returns the recorded migrations that neither the list
    nor <code>known_ids</code> names, in id order: the set
    <code>MigrateOptions::refuse_missing</code> refuses, with nothing refused, for a caller
    that would rather warn. It returns the history rows rather than ids &mdash; a missing
    migration is in nothing the caller holds, so its row is all there is to say when it ran
    and whether it finished. A read of the history alone: it never calls
    <code>load_statements</code>.</p>
    <p><code>migration_checksum()</code> is exposed so a tool can show <em>why</em> a migration
    is reported as changed.</p>
  </div>
</div>

<div class="api">
  <div class="api-sig">struct schemata::AppliedMigration {
    std::string id;
    std::string applied_at;   <span class="tok-comment">// YYYY-MM-DD HH:MM:SS.ffffff, UTC</span>
    std::string checksum;
    std::size_t steps = 0;    <span class="tok-comment">// statements recorded as run</span>
    bool        complete = false;
};</div>
  <div class="api-body">
    <p><code>steps</code> is only ever 0 or all of them on SQLite, where the whole run is one
    transaction. On the MySQL family it is what lets a migration that died partway pick up
    where it stopped.</p>
  </div>
</div>

<h2 id="dry-run">Checking before running</h2>

<pre><code data-lang="cpp">schemata::MigrateOptions options;
options.dry_run = <span class="tok-key">true</span>;

<span class="tok-key">const</span> <span class="tok-key">auto</span> plan = schemata::migrate(*connection, migrations(), options);
<span class="tok-key">for</span> (<span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; id : plan.applied) {
    std::println(<span class="tok-str">"would apply {}"</span>, id);
}

<span class="tok-comment">// Or just ask:</span>
<span class="tok-key">for</span> (<span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; id : schemata::pending_migrations(*connection, migrations())) {
    std::println(<span class="tok-str">"pending: {}"</span>, id);
}</code></pre>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'snapshot',
  category: 'Schema management',
  title: 'Reading a live schema',
  summary: 'SchemaSnapshot and read_schema(): what Schemata can see of a database, and what it deliberately keeps that it does not model.',
  keywords: ['SchemaSnapshot', 'read_schema', 'list_tables', 'SnapshotTable', 'SnapshotColumn',
             'SnapshotIndex', 'SnapshotForeignKey', 'declared_type', 'identity_sequence',
             'triggers', 'information_schema', 'pragma', 'constraint_backed',
             'internal_table_prefix'],
  body: String.raw`
<h2 id="read">read_schema()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] SchemaSnapshot read_schema(driver::Connection&amp; connection);</div>
  <div class="api-body">
    <p>Reads the live schema through a connection. Implemented entirely in terms of SQL over
    the abstract <code>Connection</code> &mdash; <code>information_schema</code> on the MySQL
    family, <code>pragma_*</code> on SQLite &mdash; so it lives in <code>sch_core</code>
    rather than in an engine archive, and needs no vendor header.</p>
    <p>Schemata's own bookkeeping tables and the engines' internal tables are excluded, so the
    differ never proposes dropping them.</p>
    <p>On MySQL and MariaDB it costs a fixed number of statements whatever the number of
    tables &mdash; nine on MySQL, eight on MariaDB &mdash; as each catalog is read once for the
    whole schema. On SQLite it is several statements a table.</p>
  </div>
</div>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::vector&lt;std::string&gt; list_tables(driver::Connection&amp; connection,
                                                   std::string_view schema = {});</div>
  <div class="api-body">
    <p>The names of the tables <code>read_schema()</code> would read, in its order, and nothing
    else about them, in one statement: base tables, never a view, a sequence or the
    bookkeeping tables. <code>schema</code> names another schema on MySQL and MariaDB; it is
    bound as a value, and the session stays where it is.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">const</span> <span class="tok-key">auto</span> snapshot = schemata::read_schema(*connection);

std::println(<span class="tok-str">"{} tables on {}"</span>,
             snapshot.tables.size(), schemata::to_string(snapshot.dialect));

<span class="tok-key">if</span> (<span class="tok-key">const</span> <span class="tok-key">auto</span>* users = snapshot.find(<span class="tok-str">"users"</span>)) {
    <span class="tok-key">for</span> (<span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; c : users-&gt;columns) {
        std::println(<span class="tok-str">"  {} {}{}"</span>, c.name, c.declared_type,
                     c.nullable ? <span class="tok-str">""</span> : <span class="tok-str">" NOT NULL"</span>);
    }
}</code></pre>

<h2 id="snapshot">SchemaSnapshot</h2>

<div class="api">
  <div class="api-sig">struct schemata::SchemaSnapshot {
    Dialect                    dialect;
    std::vector&lt;SnapshotTable&gt; tables;

    const SnapshotTable* find(std::string_view wanted) const;
};</div>
</div>

<h2 id="table">SnapshotTable</h2>

<div class="api">
  <div class="api-sig">struct schemata::SnapshotTable {
    std::string                     name;
    std::vector&lt;SnapshotColumn&gt;     columns;
    std::vector&lt;SnapshotIndex&gt;      indexes;
    std::vector&lt;SnapshotForeignKey&gt; foreign_keys;

    std::optional&lt;std::int64_t&gt; identity_sequence;
    std::string                 collation;      <span class="tok-comment">// table default; scaffolder only</span>
    std::vector&lt;std::string&gt;    triggers;       <span class="tok-comment">// SQLite; verbatim CREATE text</span>

    const SnapshotColumn*     find_column(std::string_view) const;
    const SnapshotIndex*      find_index(std::string_view) const;
    const SnapshotForeignKey* find_foreign_key(std::string_view) const;
    std::vector&lt;const SnapshotColumn*&gt; key_columns() const;
};</div>
  <div class="api-body">
    <p>The last three fields are read for things Schemata does <em>not</em> model, and exist so
    that a rebuild does not destroy them.</p>
  </div>
</div>

<div class="table-wrap">
<table>
<thead><tr><th>Field</th><th>Read for</th></tr></thead>
<tbody>
<tr><td><code>identity_sequence</code></td>
    <td>SQLite's <code>AUTOINCREMENT</code> high-water mark, kept in
        <code>sqlite_sequence</code>. <code>DROP TABLE</code> deletes the row with the table,
        so a rebuild has to put it back &mdash; otherwise the next insert reuses an id a
        deleted row once had.</td></tr>
<tr><td><code>collation</code></td>
    <td>The table default. <strong>Never diffed</strong> &mdash; Schemata models a column's
        collation, not a table's. It is what lets the scaffolder tell a deliberate column from
        one that merely inherits. Empty on SQLite, which has no table default.</td></tr>
<tr><td><code>triggers</code></td>
    <td>SQLite only. A rebuild drops the table, which drops its triggers with it. Schemata does
        not model triggers and never diffs them; this is what it takes not to destroy one
        silently.</td></tr>
</tbody>
</table>
</div>

<h2 id="column">SnapshotColumn</h2>

<div class="api">
  <div class="api-sig">struct schemata::SnapshotColumn {
    std::string name;
    ColumnType  type;             <span class="tok-comment">// normalised into Schemata's vocabulary</span>
    std::string declared_type;    <span class="tok-comment">// exactly as the engine spelled it</span>

    bool nullable, primary_key, identity;

    std::optional&lt;int&gt;         max_length;
    std::optional&lt;std::string&gt; default_sql;

    bool                     fixed_length;
    std::optional&lt;int&gt;       precision;
    std::optional&lt;int&gt;       scale;
    std::vector&lt;std::string&gt; allowed;
    bool                     on_update_now;

    std::string collation;        <span class="tok-comment">// as the engine spells it; not normalised</span>
};</div>
  <div class="api-body">
    <p><code>type</code> is necessarily lossy on SQLite, which has affinities rather than types
    and cannot distinguish a boolean from an integer or a timestamp from any other text. The
    differ compares at whatever granularity the engine can actually represent &mdash; see
    <code>comparable_type</code>.</p>
    <p><code>declared_type</code> is kept because <code>VARCHAR(255)</code> and
    <code>TEXT</code> normalise to the same <code>ColumnType</code>, but only one of them is
    what the database actually says. The scaffolder needs the difference.</p>
    <p><strong>Every field from <code>fixed_length</code> down has to survive the round
    trip</strong>, or the differ sees drift on a database that already matches.</p>
    <p><code>collation</code> is the one thing here that is <em>not</em> normalised into a
    Schemata vocabulary, because there is no portable one to normalise into.</p>
  </div>
</div>

<h2 id="index">SnapshotIndex</h2>

<div class="api">
  <div class="api-sig">struct schemata::SnapshotIndex {
    std::string              name;
    std::vector&lt;std::string&gt; columns;
    bool                     unique;
    bool                     primary;             <span class="tok-comment">// it is the primary key</span>
    bool                     constraint_backed;   <span class="tok-comment">// it exists only to back a constraint</span>
};</div>
  <div class="api-body">
    <p>Those last two flags are what stop the differ churning. Both engines report the primary
    key as an index; treating it as one would make the differ drop and recreate it every run.</p>
    <p>A constraint-backed index is one InnoDB created for a foreign key whose columns were not
    already indexed, or one SQLite created for an inline <code>UNIQUE</code>. The model never
    declares it, the server refuses to drop it while the constraint stands, and diffing it
    would propose a destructive drop on every run &mdash; which makes
    <code>ensure_schema</code> refuse the whole diff, legitimate operations included.</p>
    <p>On the MySQL family the flag is read off the name: an index named as a foreign key on
    its table. The server refuses to drop it only while nothing else leads with the key's
    columns, so once the model covers the key the differ drops an index of InnoDB's shape
    (not unique, over exactly the key's columns) as a widening operation rather than hiding
    it.</p>
  </div>
</div>

<h2 id="fk">SnapshotForeignKey</h2>

<div class="api">
  <div class="api-sig">struct schemata::SnapshotForeignKey {
    std::string              name;
    std::vector&lt;std::string&gt; columns;
    std::string              referenced_table;
    std::vector&lt;std::string&gt; referenced_columns;
    ReferentialAction        on_delete;
    ReferentialAction        on_update;
};</div>
</div>

<h2 id="internal">Schemata's own tables</h2>

<div class="api">
  <div class="api-sig">inline constexpr std::string_view internal_table_prefix = "__schemata_";
inline constexpr std::string_view meta_table       = "__schemata_meta";
inline constexpr std::string_view migrations_table = "__schemata_migrations";</div>
  <div class="api-body">
    <p>Excluded from every snapshot. Anything under the prefix is Schemata's and the differ
    leaves it alone. A model cannot declare such a table, and a later release may add
    one.</p>
  </div>
</div>

<h3>What a reader outside the library may rely on</h3>

<p>Five columns of <code>__schemata_migrations</code>, which holds a row for each migration
<code>migrate()</code> has started, read by name with plain SQL:</p>

<table>
<tr><th>Column</th><th>Holds</th></tr>
<tr><td><code>id</code></td><td><code>Migration::id</code>, byte for byte &mdash; binary on
MySQL and MariaDB, so compared as bytes</td></tr>
<tr><td><code>applied_at</code></td><td>when it was first started, as text:
<code>YYYY-MM-DD HH:MM:SS.ffffff</code>, UTC</td></tr>
<tr><td><code>complete</code></td><td>1 once it has run to its end, or was recorded as run
without running; 0 while it is started and unfinished</td></tr>
<tr><td><code>note</code></td><td><code>Migration::note</code>, or NULL where none was
given</td></tr>
<tr><td><code>applied_by</code></td><td><code>MigrateOptions::applied_by</code>, or NULL where
none was given</td></tr>
</table>

<p>Their names and what they mean stay; their types may widen, as <code>id</code>'s did once.
A history table made before rc.10 has no <code>note</code> or <code>applied_by</code> until a
<code>migrate()</code> run by a user who may ALTER adds them.</p>

<p>Everything else is internal. <code>checksum</code> is a hash whose input and form are the
library's own, and which differs while a migration is running from what it is once done;
<code>steps</code> is resume progress, counted against a statement list the table does not
hold. <code>applied_migrations()</code> reads every column and is the way to read those two.
<code>__schemata_meta</code> is internal whole &mdash; its keys, its values and whether it
exists at all; <code>recorded_fingerprint()</code> reads what it records of the model. So is
the name of the lock <code>migrate()</code> and <code>ensure_schema()</code> take on MySQL and
MariaDB.</p>

<div class="warn">
  <span class="note-title">Read them; never write them</span>
  <p>Deleting a history row has <code>migrate()</code> run that migration again, and dropping
  the table runs every one. Clearing <code>__schemata_meta</code> is not a supported way to
  make <code>ensure_schema()</code> read the live schema: it does that today, because an empty
  record matches no model, but the table may come to hold more than a fingerprint, and a
  delete races with a run in another process. Set <code>DiffOptions::ignore_fingerprint</code>,
  which reads the live schema for that one run and records what it settles as any run
  does.</p>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'scaffolding',
  category: 'Schema management',
  title: 'Scaffolding',
  summary: 'Reverse-engineering a live database into C++ entities: the CLI, the naming rules, what it can and cannot infer, and how to keep regenerating.',
  keywords: ['scaffold', 'reverse engineer', 'CLI', 'schemata scaffold', '--from', '--out',
             '--namespace', '--context', '--custom-hooks', '--dry-run', 'entity_name',
             'identifier', 'cpp_type', 'GeneratedFile', 'singularise', 'SCHEMATA_PASSWORD',
             'custom.inl', 'emit'],
  body: String.raw`
<h2 id="cli">The tool</h2>

<pre><code data-lang="text">schemata scaffold --from &lt;connection&gt; --out &lt;dir&gt; [options]

connection:
  sqlite:&lt;path&gt;
  mysql://&lt;user&gt;@&lt;host&gt;[:&lt;port&gt;]/&lt;database&gt;
  mariadb://&lt;user&gt;@&lt;host&gt;[:&lt;port&gt;]/&lt;database&gt;

options:
  --namespace &lt;ns&gt;   namespace for the entities (default: model)
  --context &lt;name&gt;   context file and factory name (default: Schema)
  --custom-hooks     emit an #include "&lt;Entity&gt;.custom.inl" hook
  --dry-run          list what would be written, write nothing
  --version          print the version and exit</code></pre>

<div class="danger-note">
  <span class="note-title">The password comes from SCHEMATA_PASSWORD</span>
  <p>It is deliberately <strong>not</strong> a command-line option: arguments are visible to
  every process on the machine and are kept in shell history.</p>
</div>

<pre><code data-lang="bash">export SCHEMATA_PASSWORD='...'
schemata scaffold --from 'mysql://app@db.internal/shop' \
                  --out src/model --namespace shop --context ShopSchema</code></pre>

<pre><code data-lang="bash"># See what it would do first.
schemata scaffold --from 'sqlite:app.db' --out src/model --dry-run</code></pre>

<div class="note">
  <span class="note-title">One MySQL-family client, loaded only when it is needed</span>
  <p>The tool links SQLite and one of the two MySQL-family archives &mdash; Oracle's client
  where it was built, MariaDB Connector/C otherwise &mdash; and serves both
  <code>mysql://</code> and <code>mariadb://</code> through it, because the dialect is read
  from the server. It cannot link both: the two clients export the same functions.</p>
  <p>On Windows that client's DLL is delay-loaded, so <code>--version</code> and a SQLite
  scaffold run on a machine without it. Connecting to a server needs it on
  <code>PATH</code> or beside <code>schemata.exe</code>, and a missing one is reported by
  name.</p>
</div>

<h2 id="output">What it writes</h2>

<p>One header per entity, plus one context header.</p>

<pre><code data-lang="text">src/model/
  User.h            struct User { ... };
  Post.h            struct Post { ... };
  ShopSchema.h      every describe(), plus make_shop_schema_model()</code></pre>

<p><code>--namespace</code> takes one identifier or several joined by <code>::</code>. A
segment named <code>std</code> or <code>schemata</code> is refused: the generated headers name
<code>std::</code> and <code>schemata::</code> from inside the namespace they open, and either
name would capture those lookups so that nothing generated compiled. Two tables whose entity
names differ only in case are refused as well, and so is an entity named like the context in
another case &mdash; <code>OrderItem.h</code> and <code>Orderitem.h</code> are one file on
Windows and macOS.</p>

<div class="note">
  <span class="note-title">Why every describe() lives in the context header</span>
  <p>Not only because it is EF Core's shape, but because it is the shape that works in C++:
  <code>belongs_to&lt;Parent&gt;</code> needs <code>Parent</code> to be a complete type, and two
  entities that reference each other cannot both include the other. Collecting the descriptions
  in one file that includes them all removes the ordering problem entirely.</p>
</div>

<h2 id="overwrite">Regenerating safely</h2>

<div class="tip">
  <span class="note-title">The tool refuses to overwrite a file it did not write</span>
  <p>Every generated file starts with a marker line. A file without it is left alone, and the
  tool checks <em>every</em> target before writing any of them &mdash; so a collision leaves
  the directory as it was rather than half-rewritten.</p>
</div>

<h3 id="hooks">--custom-hooks</h3>

<div class="api">
  <div class="api-sig">bool schemata::scaffold::Options::custom_hooks = false;</div>
  <div class="api-body">
    <p>Emits an <code>#include "&lt;Entity&gt;.custom.inl"</code> inside each generated struct.
    C++ has no partial classes, so there is no clean way to add a member to a generated type
    and keep regenerating it. The hook is the least bad option: re-scaffolding overwrites the
    generated file and leaves the <code>.inl</code> alone.</p>
    <p>Off by default, because an include of a file that does not exist is a build error, and
    most callers never edit.</p>
  </div>
</div>

<h2 id="library">The library behind it</h2>

<div class="api">
  <div class="api-sig">namespace schemata::scaffold {

struct Options {
    std::string name_space   = "model";
    std::string context      = "Schema";
    bool        custom_hooks = false;
};

struct GeneratedFile { std::string path, content; };

[[nodiscard]] std::vector&lt;GeneratedFile&gt; emit(const SchemaSnapshot&amp; snapshot,
                                              const Options&amp; options = {});
}</div>
  <div class="api-body">
    <p><strong>Pure text production from a snapshot.</strong> Nothing here opens a connection,
    so every naming rule, type mapping and relationship inference is testable against a fixture
    with no database present.</p>
    <p>It also shares the reader with the differ, so what is scaffolded and what is diffed can
    never disagree about what the database contains.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">const</span> <span class="tok-key">auto</span> snapshot = schemata::read_schema(*connection);

schemata::scaffold::Options options;
options.name_space = <span class="tok-str">"shop"</span>;
options.context    = <span class="tok-str">"ShopSchema"</span>;

<span class="tok-key">for</span> (<span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; file : schemata::scaffold::emit(snapshot, options)) {
    std::println(<span class="tok-str">"=== {} ==="</span>, file.path);
    std::println(<span class="tok-str">"{}"</span>, file.content);
}</code></pre>

<h2 id="naming">Naming rules</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::string entity_name(std::string_view table);
[[nodiscard]] std::string identifier(std::string_view name);
[[nodiscard]] std::string cpp_type(const SnapshotColumn&amp; column);</div>
  <div class="api-body">
    <p>Exposed because the rules are worth testing directly.</p>
  </div>
</div>

<div class="table-wrap">
<table>
<thead><tr><th>Database</th><th>Generated</th></tr></thead>
<tbody>
<tr><td><code>blog_posts</code></td><td><code>struct BlogPost</code></td></tr>
<tr><td><code>order-items</code></td><td>member <code>order_items</code></td></tr>
<tr><td><code>2fa_secret</code></td><td>member <code>_2fa_secret</code></td></tr>
<tr><td><code>class</code></td><td>member <code>class_</code></td></tr>
</tbody>
</table>
</div>

<div class="warn">
  <span class="note-title">Singularisation is a heuristic and will get names wrong</span>
  <p>It is a rule set over English plurals, not a dictionary. That is tolerable for generated
  code a human reads once and renames &mdash; and the alternative is worse.</p>
</div>

<p>Whatever a member ends up called, <strong>the database name is still what
<code>describe()</code> emits</strong>, so the mapping stays correct however the identifier is
spelled.</p>

<h2 id="collations">Collations in scaffolded output</h2>

<p>A <code>.collation(&hellip;)</code> is emitted only where a column <strong>deviates from its
table default</strong>, and an alias block is generated with the source dialect filled in and
the other two commented out for you to complete.</p>

<pre><code data-lang="cpp">m.collation(<span class="tok-str">"utf8mb4_bin"</span>, schemata::Dialect::mariadb, <span class="tok-str">"utf8mb4_bin"</span>);
<span class="tok-comment">// m.collation("utf8mb4_bin", schemata::Dialect::mysql,  "...");
// m.collation("utf8mb4_bin", schemata::Dialect::sqlite, "...");</span></code></pre>

<p>See <a href="#/collations">Collations</a> for why it is deviations only.</p>

<h2 id="after">After scaffolding</h2>

<ol>
  <li><strong>Run <code>validate()</code> for every dialect you intend to support.</strong> A
      schema that works on the engine it came from may not be expressible on another &mdash;
      duplicate index names and unbounded indexed text are the two usual finds.</li>
  <li><strong>Run <code>verify_schema()</code> against the source database.</strong> An empty
      diff is the proof that the round trip closed. Anything it reports is a place the model
      does not say what the database says.</li>
  <li><strong>Rename what the heuristics got wrong</strong>, and fill in the collation aliases
      for the dialects you did not scaffold from.</li>
</ol>

<pre><code data-lang="cpp"><span class="tok-comment">// The test worth writing straight after a scaffold:</span>
<span class="tok-key">const</span> <span class="tok-key">auto</span> model = shop::make_shop_schema_model();

<span class="tok-key">for</span> (<span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; problem : model.validate(connection-&gt;dialect())) {
    std::println(stderr, <span class="tok-str">"{}"</span>, problem);
}

<span class="tok-key">const</span> <span class="tok-key">auto</span> drift = schemata::verify_schema(*connection, model);
std::println(<span class="tok-str">"round trip: {} operation(s)"</span>, drift.operations.size());</code></pre>
`
});
