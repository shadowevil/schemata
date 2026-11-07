window.SCHEMATA_DOCS = window.SCHEMATA_DOCS || [];

/* ===================================================================== *
 * Data access
 * ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'connecting',
  category: 'Data access',
  title: 'Connecting',
  summary: 'Opening a connection to each engine, what the options mean, and why the dialect comes from the server rather than the archive you linked.',
  keywords: ['connect', 'sqlite', 'mysql', 'mariadb', 'SqliteOptions', 'MySqlOptions',
             'MariaDbOptions', 'WAL', 'busy_timeout', 'foreign_keys', 'charset', 'utf8mb4',
             'socket', 'dialect', 'server_version', 'connection_error', 'memory'],
  body: String.raw`
<h2 id="factories">One factory per engine</h2>

<p>Each backend archive exports exactly one factory. Include its header, link its archive,
and you get a <code>std::unique_ptr&lt;driver::Connection&gt;</code>. There is no
preprocessor switch and no runtime registry: the backend you get is the archive you
linked.</p>

<div class="table-wrap">
<table>
<thead><tr><th>Engine</th><th>Header</th><th>Archive</th><th>Factory</th></tr></thead>
<tbody>
<tr><td>SQLite</td><td><code>&lt;schemata/sqlite.h&gt;</code></td><td><code>sch_sqlite</code></td><td><code>schemata::sqlite(&hellip;)</code></td></tr>
<tr><td>MySQL</td><td><code>&lt;schemata/mysql.h&gt;</code></td><td><code>sch_mysql</code></td><td><code>schemata::mysql(&hellip;)</code></td></tr>
<tr><td>MariaDB</td><td><code>&lt;schemata/mariadb.h&gt;</code></td><td><code>sch_mariadb</code></td><td><code>schemata::mariadb(&hellip;)</code></td></tr>
</tbody>
</table>
</div>

<div class="tip">
  <span class="note-title">Including a header without linking its archive is a link error</span>
  <p>And the link error names the missing factory. That is the failure mode worth having:
  a silent misconfiguration would surface much later, as a program that does not speak to
  the database you thought it did.</p>
</div>

<h2 id="sqlite">SQLite</h2>

<div class="api">
  <div class="api-sig">struct schemata::SqliteOptions {
    std::string path;                            <span class="tok-comment">// file, or ":memory:"</span>
    bool        wal          = true;
    std::chrono::milliseconds busy_timeout{5000};
    bool        foreign_keys = true;
};

std::unique_ptr&lt;driver::Connection&gt; sqlite(SqliteOptions options);
std::unique_ptr&lt;driver::Connection&gt; sqlite(std::string path);   <span class="tok-comment">// defaults for the rest</span></div>
  <div class="api-body">
    <ul>
      <li><strong><code>wal</code></strong> &mdash; on by default. The rollback journal
          permits one reader <em>or</em> one writer at a time, which makes any concurrent use
          fail with <code>SQLITE_BUSY</code>. WAL allows concurrent readers alongside a single
          writer, which is what a connection pool needs to be useful at all.</li>
      <li><strong><code>busy_timeout</code></strong> &mdash; how long a blocked statement
          waits for a competing writer. Without one, contention surfaces as an immediate
          error rather than a short wait. It is a wait, not a queue: beside another process
          that writes continuously a writer can lose every try until it runs out, and then
          raises <a href="#/errors">lock_timeout</a>, which the caller should be ready to
          retry.</li>
      <li><strong><code>foreign_keys</code></strong> &mdash; on by default. SQLite leaves
          these <em>off</em> for backwards compatibility, which silently turns every declared
          relationship into documentation.</li>
    </ul>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-pp">#include</span> <span class="tok-str">&lt;schemata/sqlite.h&gt;</span>

<span class="tok-key">auto</span> db = schemata::sqlite(<span class="tok-str">"app.db"</span>);

<span class="tok-comment">// Or with options spelled out:</span>
schemata::SqliteOptions options;
options.path         = <span class="tok-str">"app.db"</span>;
options.busy_timeout = std::chrono::seconds{30};
<span class="tok-key">auto</span> patient = schemata::sqlite(options);

<span class="tok-comment">// A private in-memory database, which vanishes with the connection.
// Ideal for tests; note that each connection gets its own.</span>
<span class="tok-key">auto</span> scratch = schemata::sqlite(<span class="tok-str">":memory:"</span>);</code></pre>

<h2 id="mysql">MySQL and MariaDB</h2>

<div class="api">
  <div class="api-sig">struct schemata::MySqlOptions {
    std::string   host     = "localhost";
    std::uint16_t port     = 3306;
    std::string   user;
    std::string   password;
    std::string   database;
    std::string   charset  = "utf8mb4";
    std::string   socket;          <span class="tok-comment">// used instead of TCP when non-empty</span>
};

using schemata::MariaDbOptions = MySqlOptions;

std::unique_ptr&lt;driver::Connection&gt; mysql(MySqlOptions options);
std::unique_ptr&lt;driver::Connection&gt; mariadb(MariaDbOptions options);</div>
  <div class="api-body">
    <p>MariaDB shares MySQL's connection parameters, so the options type is an alias rather
    than a copy. The two drivers are built from the same source: the client libraries export
    the same <code>mysql_*</code> API, so only the linked library and a handful of server
    dialect differences separate them.</p>
    <p><strong><code>charset</code></strong> defaults to <code>utf8mb4</code>, not
    <code>utf8</code>. MySQL's "utf8" is a three-byte subset that cannot represent anything
    outside the basic multilingual plane, so emoji and a good deal of CJK silently fail to
    round-trip.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-pp">#include</span> <span class="tok-str">&lt;schemata/mysql.h&gt;</span>

schemata::MySqlOptions options;
options.host     = <span class="tok-str">"db.internal"</span>;
options.port     = <span class="tok-num">3306</span>;
options.user     = <span class="tok-str">"app"</span>;
options.password = std::getenv(<span class="tok-str">"DB_PASSWORD"</span>);
options.database = <span class="tok-str">"shop"</span>;

<span class="tok-key">auto</span> db = schemata::mysql(options);</code></pre>

<div class="warn">
  <span class="note-title">Credentials belong in the environment</span>
  <p>Not in source, not in a preset, not in the CMake cache. Schemata's own test suite takes
  them from environment variables and skips rather than fails when none are set, which is
  the shape worth copying.</p>
</div>

<h2 id="dialect">The dialect comes from the server</h2>

<div class="api">
  <div class="api-sig">Dialect     Connection::dialect() const noexcept;
std::string Connection::server_version() const;</div>
  <div class="api-body">
    <p>Determined at connect time from what the server says about itself, not from which
    archive was linked. <code>sch_mysql</code> pointed at a MariaDB server reports
    <code>Dialect::mariadb</code>, because the wire protocol is compatible but the DDL is
    not &mdash; and the DDL is what Schemata has to get right.</p>
  </div>
</div>

<pre><code data-lang="cpp">std::println(<span class="tok-str">"connected to {} ({})"</span>,
             schemata::to_string(db-&gt;dialect()),
             db-&gt;server_version());
<span class="tok-comment">// connected to mariadb (12.3.1-MariaDB-log)</span></code></pre>

<h3 id="version">Gating on a version</h3>

<div class="api">
  <div class="api-sig">struct schemata::ServerVersion { int major, minor, patch; bool known() const noexcept; };
ServerVersion parse_server_version(std::string_view reported);</div>
  <div class="api-body">
    <p>The two families report a version differently &mdash; <code>8.4.0</code>,
    <code>5.7.44-log</code>, <code>10.11.6-MariaDB</code>,
    <code>12.3.1-MariaDB-log</code> &mdash; but both put the numbers first, so the numbers
    are what this keeps. Anything after them is ignored.</p>
    <p><code>known()</code> is false when nothing could be parsed, which is the only honest
    answer for a server that reported something unexpected. <strong>Gate on a known version
    or not at all &mdash; never on a guess.</strong></p>
  </div>
</div>

<h2 id="lifetime">Lifetime and threading</h2>

<div class="danger-note">
  <span class="note-title">A Connection is not thread-safe</span>
  <p>And must not be shared between threads. That is not a restriction Schemata invents: the
  MySQL C API requires one connection per thread, and SQLite's threading modes make sharing a
  handle a runtime configuration question rather than a guarantee.</p>
  <p>Concurrency is served by giving each thread its own connection &mdash; which is what
  <a href="#/pool"><code>ConnectionPool</code></a> is for.</p>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'pool',
  category: 'Data access',
  title: 'ConnectionPool',
  summary: 'Sharing connections between threads with leases, what the options tune, and why liveness is checked on every checkout.',
  keywords: ['pool', 'ConnectionPool', 'PoolOptions', 'Lease', 'acquire', 'release', 'discard',
             'max_size', 'min_size', 'max_idle', 'checkout_timeout', 'thread', 'concurrency',
             'wait_timeout', 'idle', 'in_use', 'ConnectionFactory'],
  body: String.raw`
<h2 id="shape">Connections, not threads</h2>

<p>Schemata owns connections and leaves threads to you. An async or thread-pool API would
infect every signature in the library for no benefit, because the real concurrency problem is
<em>which connection a statement runs on</em>, not where the threads come from.</p>

<p>So: the pool is thread-safe, a <code>Connection</code> is not, and a lease is what gives
one thread exclusive use of one connection.</p>

<h2 id="constructing">Constructing one</h2>

<div class="api">
  <div class="api-sig">using schemata::ConnectionFactory =
    std::function&lt;std::unique_ptr&lt;driver::Connection&gt;()&gt;;

explicit ConnectionPool(ConnectionFactory factory, PoolOptions options = {});</div>
  <div class="api-body">
    <p>It takes a <em>factory</em> rather than connection options, and that is what keeps the
    pool in <code>sch_core</code>: it never names an engine, so it needs no vendor header and
    works with whichever archive you linked.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-pp">#include</span> <span class="tok-str">&lt;schemata/context/pool.h&gt;</span>
<span class="tok-pp">#include</span> <span class="tok-str">&lt;schemata/sqlite.h&gt;</span>

schemata::ConnectionPool pool([] { <span class="tok-key">return</span> schemata::sqlite(<span class="tok-str">"app.db"</span>); });</code></pre>

<pre><code data-lang="cpp"><span class="tok-comment">// Capturing options by value, so the factory outlives the scope that made it:</span>
schemata::MySqlOptions options{ .host = <span class="tok-str">"db.internal"</span>, .user = <span class="tok-str">"app"</span>,
                                .password = secret, .database = <span class="tok-str">"shop"</span> };

schemata::PoolOptions pool_options;
pool_options.max_size         = <span class="tok-num">16</span>;
pool_options.min_size         = <span class="tok-num">2</span>;
pool_options.checkout_timeout = std::chrono::seconds{<span class="tok-num">2</span>};

schemata::ConnectionPool pool(
    [options] { <span class="tok-key">return</span> schemata::mysql(options); }, pool_options);</code></pre>

<h2 id="options">PoolOptions</h2>

<div class="table-wrap">
<table>
<thead><tr><th>Field</th><th>Default</th><th>Meaning</th></tr></thead>
<tbody>
<tr><td><code>max_size</code></td><td><code>8</code></td>
    <td>Most connections open at once. A checkout beyond this waits.</td></tr>
<tr><td><code>min_size</code></td><td><code>0</code></td>
    <td>Connections kept open when nothing is using them. Held past
        <code>max_idle</code>, unlike the rest, so a bursty workload does not pay the
        handshake every time it goes quiet.</td></tr>
<tr><td><code>max_idle</code></td><td><code>300s</code></td>
    <td>How long an idle connection above <code>min_size</code> is kept before closing.</td></tr>
<tr><td><code>checkout_timeout</code></td><td><code>5000ms</code></td>
    <td>How long <code>acquire()</code> waits for one to come free before giving up.</td></tr>
</tbody>
</table>
</div>

<h2 id="acquire">Taking a connection</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] Lease ConnectionPool::acquire();
std::size_t         idle() const;
std::size_t         in_use() const;
void                close_idle();</div>
  <div class="api-body">
    <p><code>acquire()</code> opens a new connection if the pool is below
    <code>max_size</code>, otherwise waits for one to come back.</p>
    <p>It throws <code>connection_error</code> if nothing comes free within
    <code>checkout_timeout</code>, <strong>naming the limit</strong> rather than leaving the
    caller to guess why it blocked. <span class="pill pill-throws">throws</span></p>
    <p><code>close_idle()</code> closes every idle connection; leased ones are closed when
    they come back.</p>
  </div>
</div>

<h2 id="lease">Lease</h2>

<div class="api">
  <div class="api-sig">class ConnectionPool::Lease {
    driver::Connection&amp; operator*()  const;
    driver::Connection* operator-&gt;() const;
    driver::Connection&amp; get()        const;

    bool valid() const noexcept;
    explicit operator bool() const noexcept;

    void release();    <span class="tok-comment">// give it back now</span>
    void discard();    <span class="tok-comment">// give it back closed</span>
};</div>
  <div class="api-body">
    <p>Move-only. Returns the connection to the pool on destruction, so the ordinary usage is
    to let it go out of scope.</p>
    <p><strong><code>discard()</code></strong> is for when something has gone wrong on the
    connection and its state is no longer known &mdash; a half-consumed result, an abandoned
    transaction. The connection is closed rather than handed to the next caller in an unknown
    state.</p>
    <p><strong>A transaction left open does not travel.</strong> Returning a lease rolls back
    whatever transaction is still open on the connection &mdash; one Schemata counted, or one
    only the server knows about, such as a <code>BEGIN</code> sent as raw SQL &mdash; so the
    next borrower never joins work it did not start. A connection whose rollback fails is
    closed instead of returned.</p>
  </div>
</div>

<div class="tip">
  <span class="note-title">A lease may outlive the pool</span>
  <p>The shared state is kept alive by the leases themselves, so a connection returned after
  the pool is gone is simply closed rather than written through a dangling pointer.</p>
</div>

<h2 id="liveness">Liveness is checked on checkout</h2>

<div class="note">
  <span class="note-title">This is what makes the pool correct rather than merely convenient</span>
  <p>MySQL closes an idle connection after <code>wait_timeout</code> &mdash; eight hours by
  default &mdash; <em>without telling anyone</em>. A pool that handed one back unchecked
  would fail on the first statement after a quiet night, and would do it from inside
  whatever unlucky request happened to be first.</p>
</div>

<h2 id="pattern">The shape to copy</h2>

<pre><code data-lang="cpp">schemata::ConnectionPool pool([] { <span class="tok-key">return</span> schemata::sqlite(<span class="tok-str">"app.db"</span>); });
<span class="tok-key">const</span> <span class="tok-key">auto</span> model = build_model();

<span class="tok-key">auto</span> handle_request = [&amp;](<span class="tok-key">const</span> Request&amp; request) {
    <span class="tok-comment">// One lease, one Context, one unit of work, all scoped to the request.</span>
    schemata::Context db(pool.acquire(), model);

    <span class="tok-key">auto</span> user = db.find&lt;User&gt;(request.user_id);
    <span class="tok-key">if</span> (!user) { <span class="tok-key">return</span> not_found(); }

    db.track(*user);
    user-&gt;last_seen = now();
    db.save_changes();

    <span class="tok-key">return</span> ok(*user);
};   <span class="tok-comment">// the Context goes; the lease goes; the connection comes back</span></code></pre>

<p>One <code>Context</code> per unit of work is the intended usage. A <code>Context</code> is
cheap: it holds a lease, not a connection of its own.</p>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'context',
  category: 'Data access',
  title: 'Context and transactions',
  summary: 'The front door: one connection, one model, the changes pending on it, and RAII transactions that cannot be left open.',
  keywords: ['Context', 'DbContext', 'transaction', 'Transaction', 'Scope', 'begin', 'commit',
             'rollback', 'save_changes', 'find', 'query', 'add', 'track', 'remove', 'forget',
             'savepoint', 'RAII', 'unit of work', 'from_sql', 'rows_from_sql', 'execute_sql',
             'raw sql'],
  body: String.raw`
<h2 id="what">One unit of work</h2>

<p>A <code>Context</code> carries a connection, a model, and the changes pending on them.
It is the front door &mdash; but nothing under it depends on it.
<code>Query</code>, <code>ChangeTracker</code> and <code>ensure_schema</code> all work
standalone, so the <code>Context</code> exists so that you do not have to carry a connection
and a model to every call, not because anything needs it to be correct.</p>

<div class="api">
  <div class="api-sig"><span class="tok-comment">// Borrow a connection you own. It must outlive the Context.</span>
Context(driver::Connection&amp; connection, const Model&amp; model);

<span class="tok-comment">// Take ownership of a pool lease, returned when the Context is destroyed.</span>
Context(ConnectionPool::Lease lease, const Model&amp; model);</div>
  <div class="api-body">
    <p>Move-only and non-copyable. Cheap to construct, so one per unit of work is the
    intended usage.</p>
  </div>
</div>

<div class="danger-note">
  <span class="note-title">Single-thread-affine, exactly like EF Core's DbContext</span>
  <p>Change tracking is inherently per-context state, and any other rule would mean locking
  the hot path. Give each thread its own <code>Context</code> over its own lease.</p>
</div>

<h2 id="access">Access</h2>

<div class="api">
  <div class="api-sig">driver::Connection&amp; connection() const noexcept;
const Model&amp;        model()      const noexcept;
Dialect             dialect()    const;
ChangeTracker&amp;      tracker()    noexcept;</div>
  <div class="api-body">
    <p>Everything the <code>Context</code> is holding, in case you need to drop to a layer
    below it. Nothing here is a copy.</p>
  </div>
</div>

<h2 id="reading">Reading</h2>

<div class="api">
  <div class="api-sig">template &lt;typename T&gt;
[[nodiscard]] Query&lt;T&gt; query() const;

template &lt;typename T, typename V&gt;
[[nodiscard]] std::optional&lt;T&gt; find(V&amp;&amp; key) const;</div>
  <div class="api-body">
    <p><code>query&lt;T&gt;()</code> starts a <a href="#/queries">query</a> over one entity.</p>
    <p><code>find&lt;T&gt;(key)</code> loads a row by primary key, as an <strong>untracked
    copy</strong>. It returns <code>std::optional</code> rather than throwing, because a row
    that is not there is an ordinary outcome.</p>
    <p>Nothing tracks what it returns: change it and <code>save_changes()</code> saves nothing.
    To save changes to it, pass the object to <code>track()</code> before changing it.</p>
    <p>The key is converted <em>by shape</em> rather than by exact type, so
    <code>find&lt;User&gt;(7)</code> works whether the column is <code>int32</code> or
    <code>int64</code>, and <code>find&lt;User&gt;("bob")</code> works for a character
    array.</p>
    <p>Throws <code>query_build_error</code> if the entity is not registered, or if the
    primary key has more than one column &mdash; query by hand for a composite key.
    <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">auto</span> user = db.find&lt;User&gt;(<span class="tok-num">7</span>);
<span class="tok-key">if</span> (user) { std::println(<span class="tok-str">"{}"</span>, user-&gt;email); }

<span class="tok-key">auto</span> recent = db.query&lt;Order&gt;()
                .where(col(&amp;Order::placed_at) &gt;= cutoff)
                .order_by(desc(&amp;Order::placed_at))
                .take(<span class="tok-num">20</span>)
                .to_vector();</code></pre>

<div class="warn">
  <span class="note-title">find() gives you a copy, and tracking tracks that copy</span>
  <p>There is no identity map. <code>db.track(*user)</code> registers the object
  <em>you</em> hold, so it must outlive the <code>Context</code> or be released with
  <code>forget()</code>.</p>
</div>

<h3 id="raw">Raw SQL on this connection</h3>

<div class="api">
  <div class="api-sig">template &lt;typename T&gt;
[[nodiscard]] std::vector&lt;T&gt; from_sql(std::string_view sql,
                                       const std::vector&lt;Value&gt;&amp; params = {}) const;

template &lt;typename... Ts&gt;
[[nodiscard]] auto rows_from_sql(std::string_view sql,
                                 const std::vector&lt;Value&gt;&amp; params = {}) const;

std::int64_t execute_sql(std::string_view sql,
                         const std::vector&lt;Value&gt;&amp; params = {}) const;</div>
  <div class="api-body">
    <p>Hand-written SQL, run on this context's connection and inside whatever transaction it
    is in. See <a href="#/raw-sql">Raw SQL</a> for what each one does.</p>
    <p>That is the point of the forwarders: reaching for <code>connection()</code> to run a
    statement is how one ends up outside the transaction the surrounding code thinks it is
    in.</p>
  </div>
</div>

<h2 id="writing">Writing</h2>

<div class="api">
  <div class="api-sig">template &lt;typename T&gt; void add(T&amp; entity);      <span class="tok-comment">// INSERT on save</span>
template &lt;typename T&gt; void track(T&amp; entity);    <span class="tok-comment">// snapshot; UPDATE what differs</span>
template &lt;typename T&gt; void remove(T&amp; entity);   <span class="tok-comment">// DELETE on save</span>
template &lt;typename T&gt; void forget(T&amp; entity);   <span class="tok-comment">// stop tracking, discard the change</span>

std::size_t save_changes();</div>
  <div class="api-body">
    <p>Straight through to the <a href="#/tracking">change tracker</a>.</p>
    <p><code>save_changes()</code> opens a transaction of its own <strong>unless one is
    already open on this Context</strong>, in which case the changes join it and you decide
    when to commit.</p>
  </div>
</div>

<h2 id="transactions">Transactions</h2>

<p>The RAII shape matters more here than anywhere else in the library. An early return or a
thrown exception between <code>BEGIN</code> and <code>COMMIT</code> would otherwise leave the
connection inside an open transaction, holding locks, with nothing to close it.
<strong>Forgetting to commit loses work; forgetting to roll back corrupts the next thing that
connection does.</strong></p>

<h3 id="transaction-fn">transaction() &mdash; the shape to reach for</h3>

<div class="api">
  <div class="api-sig">template &lt;typename F&gt;
decltype(auto) Context::transaction(F&amp;&amp; body);</div>
  <div class="api-body">
    <p>Runs <code>body</code> inside a transaction, committing if it returns normally and
    rolling back if it throws. It cannot forget the commit, cannot leak the transaction on an
    exception, and keeps the Context's own bookkeeping straight.</p>
    <p>Returns whatever <code>body</code> returns, including nothing.</p>
  </div>
</div>

<pre><code data-lang="cpp">db.transaction([&amp;] {
    db.add(order);
    db.save_changes();              <span class="tok-comment">// joins the open transaction</span>

    <span class="tok-key">for</span> (<span class="tok-key">auto</span>&amp; line : lines) {
        line.order_id = order.id;
        db.add(line);
    }
    db.save_changes();
});                                 <span class="tok-comment">// committed here, or rolled back on a throw</span>

<span class="tok-comment">// It forwards a return value, too:</span>
<span class="tok-key">const</span> <span class="tok-key">auto</span> total = db.transaction([&amp;] {
    db.add(order);
    db.save_changes();
    <span class="tok-key">return</span> order.id;
});</code></pre>

<h3 id="begin">begin() &mdash; when the work does not fit a lambda</h3>

<div class="api">
  <div class="api-sig">[[nodiscard]] Context::Scope Context::begin();

class Context::Scope {
    void commit();
    void rollback() noexcept;
    bool finished() const noexcept;
};</div>
  <div class="api-body">
    <p>Rolls back if it goes out of scope without a commit. While one is alive,
    <code>save_changes()</code> joins it instead of opening a transaction of its own.</p>
  </div>
</div>

<pre><code data-lang="cpp">{
    <span class="tok-key">auto</span> tx = db.begin();

    db.add(invoice);
    db.save_changes();

    <span class="tok-key">if</span> (!approve(invoice)) {
        <span class="tok-key">return</span>;             <span class="tok-comment">// rolled back by ~Scope</span>
    }

    tx.commit();
}</code></pre>

<h3 id="raw-transaction">Transaction</h3>

<div class="api">
  <div class="api-sig">class schemata::Transaction {
    explicit Transaction(driver::Connection&amp; connection);   <span class="tok-comment">// BEGIN</span>
    ~Transaction();                                          <span class="tok-comment">// ROLLBACK unless committed</span>

    void commit();
    void rollback() noexcept;
    bool finished() const noexcept;
};</div>
  <div class="api-body">
    <p>The guard underneath <code>Scope</code>, usable directly on a bare connection when
    there is no <code>Context</code> in play. Move-only.</p>
    <p><code>rollback()</code> never throws: a failure there would replace whatever exception
    is already unwinding with a less useful one.</p>
  </div>
</div>

<div class="warn">
  <span class="note-title">Transactions do not nest, because neither engine nests them</span>
  <p>SQLite refuses a second <code>BEGIN</code>. MySQL's <code>START TRANSACTION</code>
  <em>silently commits whatever was in flight</em> &mdash; so a nested transaction would
  quietly end the outer one and leave half its work committed. Use
  <code>Context::savepoint()</code> for partial rollback. It marks the change tracker's
  staged work alongside the savepoint, so <code>rollback_to()</code> puts that work back to
  pending; the connection's own <code>savepoint()</code> cannot, and work rolled back
  through it is gone from the tracker with nothing raised.</p>
</div>

<div class="warn">
  <span class="note-title">DDL commits implicitly on the MySQL family</span>
  <p>Schema changes cannot participate in a transaction there at all. That is why
  <a href="#/migrations"><code>migrate()</code></a> records progress per statement rather
  than relying on one, and why <code>ensure_schema()</code> and <code>migrate()</code> refuse
  to run inside a transaction you opened.</p>
</div>

<div class="danger-note">
  <span class="note-title">A transaction the server has already ended is not carried on</span>
  <p>Schemata counts the transaction it opened, and the server can end it behind that count:
  InnoDB rolls a deadlock victim back whole, a SQLite trigger's <code>RAISE(ROLLBACK)</code>
  does the same, and on the MySQL family DDL &mdash; or a <code>COMMIT</code> or
  <code>ROLLBACK</code> sent through <code>execute_sql()</code> &mdash; ends it outright.
  Every statement inside a transaction checks, so the first one to find it gone is refused
  unsent rather than run on its own and committed at once, and so is every save, savepoint
  and commit after it. A statement that itself ends the transaction raises
  <code>query_error</code> once the engine has run it.</p>
  <p><code>Connection::transaction_loss()</code> says which it was.
  <code>rolled_back</code> means nothing in it survived: roll back and retry the work.
  <code>outcome_unknown</code> means a statement ended it and what came before may already be
  committed, so the <code>Scope</code> leaves the tracker's staged work unresolved, and the
  next save is refused until you check the data and call
  <code>tracker().commit_within()</code> or <code>tracker().rollback_within()</code>.</p>
  <p>A lock-wait timeout (error 1205) is not one of these under the default
  <code>innodb_rollback_on_timeout=0</code>: only the statement is rolled back, the transaction
  stays open, and catching the error and retrying inside it is fine. It raises
  <code>lock_timeout</code>, a <code>query_error</code>, as SQLite's <code>SQLITE_BUSY</code>
  does once the busy timeout has run out.</p>
</div>

<h2 id="schema">Schema, from the Context</h2>

<div class="api">
  <div class="api-sig">EnsureResult ensure_schema(const DiffOptions&amp; options = {});
[[nodiscard]] SchemaDiff verify_schema() const;</div>
  <div class="api-body">
    <p>The same free functions, with the connection and model already in hand. See
    <a href="#/ensure">Ensuring the schema</a>.</p>
  </div>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'queries',
  category: 'Data access',
  title: 'Queries',
  summary: 'Query<T> end to end: filtering, ordering, paging, projection, set-based writes, filtering by a relationship, and reading the SQL before you run it.',
  keywords: ['Query', 'where', 'order_by', 'take', 'skip', 'to_vector', 'first', 'count',
             'any', 'remove', 'update', 'set', 'set_null', 'Assignment', 'select',
             'projection', 'distinct', 'where_any', 'where_none', 'EXISTS', 'to_sql',
             'include', 'from', 'SqlFragment', 'paging', 'eager',
             'QueryPlan', 'Ordering', 'asc', 'desc'],
  body: String.raw`
<h2 id="shape">One template deep</h2>

<p><code>Query&lt;T&gt;</code> is deliberately thin. Every method forwards to
<code>QueryPlan</code>, which is <em>not</em> a template, so the SQL building is compiled once
for the whole program rather than once per entity. What the typed layer adds is enough type
information to materialise rows and to make <code>col(&amp;User::email) == 5</code> a compile
error.</p>

<div class="note">
  <span class="note-title">Execution is eager</span>
  <p><code>to_vector()</code> runs the statement and returns rows. There is no deferred
  iterator, no identity map and no lazy loading, so the SQL that runs is predictable from
  reading the call site &mdash; and a query that turns out to be slow is a query you can see.</p>
</div>

<h2 id="starting">Starting one</h2>

<div class="api">
  <div class="api-sig"><span class="tok-comment">// From a Context, with the connection and model already in hand:</span>
template &lt;typename T&gt; Query&lt;T&gt; Context::query() const;

<span class="tok-comment">// Or standalone:</span>
template &lt;typename T&gt;
[[nodiscard]] Query&lt;T&gt; schemata::from(driver::Connection&amp;, const Model&amp;);</div>
  <div class="api-body">
    <p>Throws <code>query_build_error</code> if the entity is not registered in the model.
    <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<div class="warn">
  <span class="note-title">from() keeps pointers to both arguments</span>
  <p>A <code>Query</code> needs a model and a connection that outlive it, so a temporary model
  is refused at compile time. Chaining straight through to <code>to_vector()</code> in one
  expression would survive one, but <code>auto q = from&lt;T&gt;(db, make_model())</code> is
  the same call and crashes on first use, and no overload can tell the two apart. Pass a
  named model. <code>Context</code> is the way not to have to think about any of it.</p>
</div>

<h2 id="filtering">Filtering</h2>

<div class="api">
  <div class="api-sig">Query&amp; where(const Predicate&amp; predicate);</div>
  <div class="api-body">
    <p>Narrows the result. <strong>Repeated calls are combined with AND</strong>, so a filter
    can be built up in a loop without tracking whether anything has been added yet.</p>
    <p>See <a href="#/predicates">Predicates</a> for how to write one.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">using</span> schemata::col;

<span class="tok-key">auto</span> q = db.query&lt;User&gt;();

<span class="tok-key">if</span> (filter.active_only) { q.where(col(&amp;User::active) == <span class="tok-key">true</span>); }
<span class="tok-key">if</span> (filter.domain)      { q.where(like(col(&amp;User::email), <span class="tok-str">"%@"</span> + *filter.domain)); }

<span class="tok-key">auto</span> rows = q.to_vector();</code></pre>

<h2 id="ordering">Ordering</h2>

<div class="api">
  <div class="api-sig">Query&amp; order_by(Ordering term);

template &lt;typename C, typename M&gt;
Query&amp; order_by(M C::*ptr);            <span class="tok-comment">// ascending, for the common case</span>

<span class="tok-comment">// Term builders, from &lt;schemata/query/plan.h&gt;:</span>
template &lt;typename C, typename M&gt; Ordering asc(M C::*ptr);
template &lt;typename C, typename M&gt; Ordering desc(M C::*ptr);</div>
  <div class="api-body">
    <p>Repeated calls append, so the terms apply in the order you wrote them.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">using</span> schemata::asc;
<span class="tok-key">using</span> schemata::desc;

db.query&lt;Order&gt;()
  .order_by(desc(&amp;Order::placed_at))
  .order_by(asc(&amp;Order::id))
  .to_vector();

db.query&lt;User&gt;().order_by(&amp;User::email).to_vector();   <span class="tok-comment">// ascending</span></code></pre>

<h2 id="paging">Paging</h2>

<div class="api">
  <div class="api-sig">Query&amp; take(std::int64_t rows);    <span class="tok-comment">// LIMIT</span>
Query&amp; skip(std::int64_t rows);    <span class="tok-comment">// OFFSET</span></div>
  <div class="api-body">
    <p>Paging without an order is not deterministic on either engine, so pair
    <code>skip()</code> with an <code>order_by()</code> that breaks every tie &mdash;
    usually by ending on the primary key.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">auto</span> page = db.query&lt;Article&gt;()
               .where(col(&amp;Article::published) == <span class="tok-key">true</span>)
               .order_by(desc(&amp;Article::published_at))
               .order_by(asc(&amp;Article::id))          <span class="tok-comment">// the tiebreaker</span>
               .skip(page_index * page_size)
               .take(page_size)
               .to_vector();</code></pre>

<h2 id="executing">Executing</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::vector&lt;T&gt;   to_vector() const;
[[nodiscard]] std::optional&lt;T&gt; first()     const;
[[nodiscard]] std::int64_t     count()     const;
[[nodiscard]] bool             any()       const;
std::int64_t                   remove();</div>
  <div class="api-body">
    <ul>
      <li><strong><code>to_vector()</code></strong> runs the statement and materialises every
          row.</li>
      <li><strong><code>first()</code></strong> applies <code>take(1)</code> to a copy and
          returns <code>std::nullopt</code> when nothing matches &mdash; an optional rather
          than a throwing accessor, because a row that is not there is an ordinary
          outcome.</li>
      <li><strong><code>count()</code></strong> emits <code>SELECT COUNT(*)</code> over the
          same filter, <em>ignoring</em> <code>take()</code> and <code>skip()</code>. That is
          what you want for a page count.</li>
      <li><strong><code>any()</code></strong> drops any <code>include()</code> first: the
          answer is a bool, and loading the related rows of the one entity it looks at would
          be a statement per navigation spent on something nobody is going to read.</li>
    </ul>
  </div>
</div>

<h3 id="remove">remove()</h3>

<div class="api">
  <div class="api-sig">std::int64_t Query::remove();</div>
  <div class="api-body">
    <p>Deletes every matching row and returns how many went. A query with no filter deletes
    the whole table &mdash; which is what the call says, so it is not refused, but it is
    worth reading twice.</p>
  </div>
</div>

<div class="warn">
  <span class="note-title">take(), skip() and order_by() are refused, not ignored</span>
  <p>SQLite cannot express a limited <code>DELETE</code>; MySQL can. Honouring the bound
  would mean the same code deleting ten rows on one engine and all of them on the other, and
  silently dropping it would mean <code>to_sql()</code> &mdash; the documented way to check
  &mdash; showing a <code>LIMIT</code> the <code>DELETE</code> never carried.</p>
  <p>So <code>remove()</code> throws <code>query_build_error</code> instead. To delete a
  bounded set, select it first and delete by key.</p>
</div>

<h3 id="update">update()</h3>

<div class="api">
  <div class="api-sig">template &lt;typename... As&gt;
std::int64_t Query::update(As&amp;&amp;... assignments);
std::int64_t Query::update(const std::vector&lt;Assignment&gt;&amp; assignments);

<span class="tok-comment">// Assignment builders, from &lt;schemata/sql/expr.h&gt;:</span>
template &lt;typename C, typename M, typename V&gt; Assignment set(M C::*ptr, const V&amp; value);
template &lt;typename C, typename M&gt;             Assignment set_null(M C::*ptr);</div>
  <div class="api-body">
    <p>Writes every matching row in <strong>one statement</strong>, and returns how many the
    engine reported changed. The counterpart to <code>remove()</code>, and the way to avoid
    loading ten thousand entities to flip one flag on each.</p>
    <p><code>set()</code> is typed through the same rule the comparison operators use, so
    <code>set(&amp;User::active, 5)</code> does not compile for the same reason
    <code>col(&amp;User::active) == 5</code> does not.</p>
  </div>
</div>

<pre><code data-lang="cpp">auto changed = db.query&lt;User&gt;()
                 .where(col(&amp;User::last_seen) &lt; cutoff)
                 .update(set(&amp;User::active, false),
                         set(&amp;User::deactivated_reason, "idle"));</code></pre>

<div class="danger-note">
  <span class="note-title">This bypasses the change tracker</span>
  <p>Nothing is staged and nothing is snapshotted. An entity already tracked in a
  <code>Context</code> keeps the values it had, so a later <code>save_changes()</code> on
  that entity writes them back over this. Bulk writes and tracked writes are two ways of
  owning the same row; pick one per row. <code>remove()</code> has the same property.</p>
</div>

<p>Four things are refused rather than attempted, each throwing
<code>query_build_error</code> <span class="pill pill-throws">throws</span>:</p>

<ul>
  <li><strong>An empty assignment list.</strong> An empty <code>SET</code> is a syntax error
      on both engines, and an update that changes nothing is a call that meant to change
      something.</li>
  <li><strong>Assigning a key column.</strong> A set-based key rewrite cannot be followed by
      the change tracker, and where foreign keys are not enforced it silently orphans every
      child row. Changing a key is a per-row decision with per-row consequences, so it goes
      through a <code>Context</code> where those consequences are visible.</li>
  <li><strong>Writing null into a NOT NULL column.</strong> Caught here rather than at the
      server, where it arrives as a constraint violation naming the column but not the
      call.</li>
  <li><strong><code>take()</code> and <code>skip()</code>.</strong> The same reason
      <code>remove()</code> refuses them: SQLite cannot express a limited
      <code>UPDATE</code>, so honouring the bound would mean the same code updating ten rows
      on one engine and all of them on the other.</li>
</ul>

<div class="warn">
  <span class="note-title">The return value counts different things on different engines</span>
  <p>SQLite reports rows <em>matched</em>; the MySQL family reports rows <em>changed</em>. A
  row that is present and already holds the new values is counted by one and not the other,
  so do not use the number as a test of whether the rows were there.</p>
</div>

<h2 id="projection">Projection &mdash; select()</h2>

<div class="api">
  <div class="api-sig">template &lt;typename... Items&gt;
[[nodiscard]] auto Query::select(Items... items) const;</div>
  <div class="api-body">
    <p>Reads a subset of columns instead of whole entities. Each item is either a mapped
    member or an <a href="#/aggregates">aggregate</a> over one.</p>
    <p><strong>One item comes back as a plain vector</strong> of that type; two or more as a
    vector of tuples, in the order named. A one-element tuple is a nuisance at every call
    site and there is nothing it disambiguates.</p>
    <p>The query itself is not modified, so one filter can be read several ways.</p>
  </div>
</div>

<pre><code data-lang="cpp">auto emails = db.query&lt;User&gt;().order_by(&amp;User::id).select(&amp;User::email);
<span class="tok-comment">// std::vector&lt;std::string&gt;</span>

auto pairs = db.query&lt;User&gt;().order_by(&amp;User::id).select(&amp;User::id, &amp;User::email);
<span class="tok-comment">// std::vector&lt;std::tuple&lt;std::int64_t, std::string&gt;&gt;</span>

for (const auto&amp; [id, email] : pairs) {
    std::println("{} {}", id, email);
}</code></pre>

<p>A nullable column keeps its <code>std::optional</code> through the projection, so absent
and empty stay different things.</p>

<div class="note">
  <span class="note-title">Why this is worth reaching for</span>
  <p><code>to_vector()</code> always builds whole entities. On a table with forty columns,
  asking for two still costs forty &mdash; over the wire, and again in construction.</p>
</div>

<h3 id="distinct">distinct()</h3>

<div class="api">
  <div class="api-sig">Query&amp; distinct(bool on = true);</div>
  <div class="api-body">
    <p>Emits <code>SELECT DISTINCT</code>, over whatever the select list is &mdash; which for
    an unprojected query is every mapped column.</p>
    <p><code>count()</code> follows: with <code>distinct()</code>, a grouping or an aggregate
    in play it counts <em>result rows</em> rather than table rows, by running the query as a
    derived table. Counting the table would answer a different question, and answer it
    plausibly.</p>
  </div>
</div>

<pre><code data-lang="cpp">auto authors = db.query&lt;Post&gt;().distinct().select(&amp;Post::author_id);</code></pre>

<div class="note">
  <span class="note-title">select() and include() do not combine</span>
  <p><code>include()</code> says "also load the related rows", and a projection has nowhere
  to put them. Calling both throws <code>query_build_error</code> rather than silently
  dropping one. <span class="pill pill-throws">throws</span></p>
</div>

<h2 id="include">include() &mdash; loading related rows</h2>

<div class="api">
  <div class="api-sig">template &lt;typename M&gt;
Query&amp; include(M T::*ptr);</div>
  <div class="api-body">
    <p>Also loads a navigation, <strong>in a second statement</strong>. Including the same
    navigation twice replaces what it held rather than appending to it.</p>
    <p>Throws <code>query_build_error</code> at the <code>include()</code> call if the member
    is not declared as a navigation &mdash; so the message arrives where the mistake is,
    not when the query runs. <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">auto</span> users = db.query&lt;User&gt;()
               .where(col(&amp;User::active) == <span class="tok-key">true</span>)
               .include(&amp;User::posts)
               .to_vector();

<span class="tok-key">for</span> (<span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; user : users) {
    std::println(<span class="tok-str">"{} has {} posts"</span>, user.email, user.posts.size());
}</code></pre>

<div class="note">
  <span class="note-title">Two queries rather than a join</span>
  <p>A join repeats every parent once per child, leaving the materialiser to collapse the
  duplicates and the caller to pay for the wide parent columns again on every row. With two
  child navigations it multiplies them together.</p>
  <p>Instead the parents are read, their keys collected, and the related rows fetched with a
  single <code>IN</code>. Two statements whatever the fan-out &mdash; and both of them plain
  enough to recognise in a slow query log.</p>
</div>

<h2 id="related">Filtering by a relationship</h2>

<div class="api">
  <div class="api-sig">template &lt;typename M&gt;
Query&amp; where_any(M T::*nav, const Predicate&amp; inner = Predicate{});

template &lt;typename M&gt;
Query&amp; where_none(M T::*nav, const Predicate&amp; inner = Predicate{});</div>
  <div class="api-body">
    <p>Keeps only rows that have &mdash; or do not have &mdash; a related row satisfying
    <code>inner</code>. With no <code>inner</code>, "has any related row at all", which is
    also how you ask for the orphans.</p>
    <p>Throws <code>query_build_error</code> if the member is not declared as a navigation,
    with the same message shape <code>include()</code> uses.
    <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<pre><code data-lang="cpp">auto recent_authors = db.query&lt;User&gt;()
                        .where_any(&amp;User::posts, col(&amp;Post::created_at) &gt;= march)
                        .to_vector();

auto silent = db.query&lt;User&gt;().where_none(&amp;User::posts).to_vector();

<span class="tok-comment">// Both directions work. Post::author is a reference navigation, so the key is</span>
<span class="tok-comment">// on this side and the subquery selects the parent:</span>
auto live = db.query&lt;Post&gt;()
              .where_any(&amp;Post::author, col(&amp;User::active) == true)
              .to_vector();</code></pre>

<div class="note">
  <span class="note-title">A correlated EXISTS, not a join</span>
  <p>The emitted statement keeps one table in its <code>FROM</code> clause:</p>
  <pre><code data-lang="sql">SELECT "users"."id", ... FROM "users"
WHERE EXISTS (SELECT 1 FROM "posts"
              WHERE "posts"."author_id" = "users"."id"
                AND ("posts"."view_count" &gt; ?))</code></pre>
  <p>A join here would not merely repeat the parent &mdash; it would change the answer.
  <code>take(10)</code> would bound child rows rather than parents, <code>count()</code>
  would report matches rather than entities, and the materialiser would hand back the same
  user once per qualifying post. Reading a child's columns is what
  <a href="#/queries/include">include()</a> is for, and the two combine freely.</p>
</div>

<div class="warn">
  <span class="note-title">The inner predicate names the related entity</span>
  <p>Inside the subquery the queried entity is <em>not</em> in scope, so naming one of its
  columns is refused. Admitting it would correlate the column to the outer row and quietly
  match every child. <span class="pill pill-throws">throws</span></p>
</div>

<p><code>where_none(nav, p)</code> is not the negation of the inner predicate applied per
related row: it asks that <em>no</em> related row satisfies <code>p</code>, which a row with
no related rows also satisfies.</p>

<h2 id="to-sql">Reading the SQL</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] SqlFragment Query::to_sql() const;

<span class="tok-comment">// The SQL a select() or an update() with these items would run:</span>
template &lt;typename... Items&gt;
[[nodiscard]] SqlFragment Query::to_sql(Items... items) const;
[[nodiscard]] SqlFragment Query::update_sql(const std::vector&lt;Assignment&gt;&amp;) const;

struct schemata::SqlFragment {
    std::string        text;
    std::vector&lt;Value&gt; params;    <span class="tok-comment">// bound in order; never interpolated</span>
};</div>
  <div class="api-body">
    <p>The SQL this query would run, without running it. The seam the emitter tests use, and
    the one to reach for when a query does something unexpected.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">const</span> <span class="tok-key">auto</span> sql = db.query&lt;User&gt;()
                 .where(col(&amp;User::active) == <span class="tok-key">true</span> &amp;&amp;
                        col(&amp;User::email) != std::string{<span class="tok-str">"root@localhost"</span>})
                 .order_by(asc(&amp;User::id))
                 .take(<span class="tok-num">10</span>)
                 .to_sql();

std::println(<span class="tok-str">"{}"</span>, sql.text);
<span class="tok-comment">// SELECT "id", "email", "active" FROM "users"
//   WHERE ("active" = ? AND "email" &lt;&gt; ?) ORDER BY "id" ASC LIMIT ?</span></code></pre>

<h2 id="columns">What SELECT names</h2>

<p>Columns are named explicitly and in the model's declaration order &mdash; never
<code>SELECT *</code>. That lets the materialiser read them positionally without a second
lookup, and it means a column added to the table out of band cannot shift the mapping
underneath you.</p>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'aggregates',
  category: 'Data access',
  title: 'Aggregates and grouping',
  summary: 'sum, avg, minimum, maximum, count and count_distinct; group_by and having; and the one query shape Schemata refuses on every engine.',
  keywords: ['aggregate', 'sum', 'avg', 'average', 'minimum', 'maximum', 'min', 'max',
             'count', 'count_distinct', 'group_by', 'GROUP BY', 'having', 'HAVING',
             'Agg', 'Aggregate', 'AggregateOp', 'ONLY_FULL_GROUP_BY', 'total',
             'select', 'grouping', 'DISTINCT'],
  body: String.raw`
<h2 id="scalar">One number</h2>

<p>For a single figure over the filtered set there is a scalar form on
<a href="#/queries">Query</a>:</p>

<div class="api">
  <div class="api-sig">template &lt;typename M&gt; auto Query::sum(M T::*ptr) const;
template &lt;typename M&gt; std::optional&lt;double&gt; Query::avg(M T::*ptr) const;
template &lt;typename M&gt; auto Query::minimum(M T::*ptr) const;
template &lt;typename M&gt; auto Query::maximum(M T::*ptr) const;
template &lt;typename M&gt; std::int64_t Query::count(M T::*ptr) const;
template &lt;typename M&gt; std::int64_t Query::count_distinct(M T::*ptr) const;

std::int64_t Query::count() const;            <span class="tok-comment">// COUNT(*)</span>
template &lt;typename R&gt; R Query::total(const Agg&lt;R&gt;&amp;) const;</div>
  <div class="api-body">
    <p>Each runs one statement and respects the query's filter.</p>
    <p><code>count()</code> with no argument is <code>COUNT(*)</code>;
    <code>count(&amp;T::m)</code> is <code>COUNT(column)</code>, which on a nullable column is
    deliberately not the same number.</p>
  </div>
</div>

<pre><code data-lang="cpp">auto q = db.query&lt;Sale&gt;().where(col(&amp;Sale::region) == "north");

auto total   = q.sum(&amp;Sale::amount);        <span class="tok-comment">// std::optional&lt;double&gt;</span>
auto mean    = q.avg(&amp;Sale::amount);        <span class="tok-comment">// std::optional&lt;double&gt;</span>
auto biggest = q.maximum(&amp;Sale::amount);
auto lines   = q.count();                   <span class="tok-comment">// std::int64_t</span>

std::println("{} sales totalling {}", lines, total.value_or(0.0));</code></pre>

<div class="warn">
  <span class="note-title">Everything but count returns std::optional</span>
  <p><code>SUM</code> of no rows is null, not zero. Reporting it as zero would turn "no sales
  this month" into "sales of nothing this month" &mdash; the same number a real zero gives,
  with no way to tell them apart. The same holds for a group whose values are all null.</p>
  <p><code>COUNT</code> is the exception, and is zero.</p>
</div>

<div class="note">
  <span class="note-title">Why minimum and maximum are spelled out</span>
  <p><code>&lt;windows.h&gt;</code> defines <code>min</code> and <code>max</code> as
  function-like macros. Such a macro expands wherever the name is followed by
  <code>(</code> &mdash; including after a <code>.</code>, so
  <code>query.min(&amp;T::m)</code> would break for any consumer who includes that header
  without <code>NOMINMAX</code>. This library's headers are tested against exactly that.</p>
</div>

<h3 id="sum-type">What sum() returns</h3>

<p>An integer column totals to <code>std::int64_t</code> so an exact total stays exact past
2<sup>53</sup>; anything else totals to <code>double</code>. What that cannot carry is a
total which overflows 64 bits &mdash; the MySQL family would have held it as
<code>DECIMAL</code>, SQLite would have spilled to a float. Widening the return type to cover
it would make every ordinary total awkward to use, so the limit is stated here instead.</p>

<h2 id="builders">Aggregate builders</h2>

<p>The free functions build an aggregate you can pass to <code>select()</code>,
<code>having()</code> or <code>order_by()</code>. They live in
<code>&lt;schemata/sql/expr.h&gt;</code>. <span class="pill pill-header">schemata/sql/expr.h</span></p>

<div class="api">
  <div class="api-sig">Agg&lt;std::int64_t&gt; count();
template &lt;typename C, typename M&gt; Agg&lt;std::int64_t&gt; count(M C::*ptr);
template &lt;typename C, typename M&gt; Agg&lt;std::int64_t&gt; count_distinct(M C::*ptr);
template &lt;typename C, typename M&gt; Agg&lt;std::optional&lt;...&gt;&gt; sum(M C::*ptr);
template &lt;typename C, typename M&gt; Agg&lt;std::optional&lt;double&gt;&gt; avg(M C::*ptr);
template &lt;typename C, typename M&gt; Agg&lt;std::optional&lt;M&gt;&gt; minimum(M C::*ptr);
template &lt;typename C, typename M&gt; Agg&lt;std::optional&lt;M&gt;&gt; maximum(M C::*ptr);</div>
  <div class="api-body">
    <p><code>Agg&lt;R&gt;</code> carries the C++ type its result comes back as, which is what
    makes <code>select(sum(&amp;Sale::amount))</code> produce a number rather than a
    <code>Value</code>, and <code>having(sum(&amp;Sale::amount) &gt; "x")</code> a compile
    error.</p>
    <p><code>sum</code> and <code>avg</code> require a numeric column; the rest accept any
    storable one.</p>
  </div>
</div>

<h2 id="grouping">group_by() and having()</h2>

<div class="api">
  <div class="api-sig">template &lt;typename... Ms&gt; Query&amp; group_by(Ms T::*... ptrs);
Query&amp; having(const Predicate&amp; predicate);

<span class="tok-comment">// Ordering by an aggregate:</span>
template &lt;typename R&gt; Ordering asc(const Agg&lt;R&gt;&amp;);
template &lt;typename R&gt; Ordering desc(const Agg&lt;R&gt;&amp;);
template &lt;typename R&gt; Query&amp; order_by(const Agg&lt;R&gt;&amp;);</div>
  <div class="api-body">
    <p><code>having()</code> narrows the <em>groups</em>, and may name aggregates;
    <code>where()</code> narrows the rows before they are grouped. Repeated
    <code>having()</code> calls combine with AND, like <code>where()</code>.</p>
  </div>
</div>

<pre><code data-lang="cpp">auto by_author = db.query&lt;Post&gt;()
                   .where(col(&amp;Post::published) == true)
                   .group_by(&amp;Post::author_id)
                   .having(count() &gt; 1)
                   .order_by(desc(sum(&amp;Post::view_count)))
                   .select(&amp;Post::author_id, count(), sum(&amp;Post::view_count));

<span class="tok-comment">// std::vector&lt;std::tuple&lt;std::int64_t, std::int64_t, std::optional&lt;std::int64_t&gt;&gt;&gt;</span>
for (const auto&amp; [author, posts, views] : by_author) {
    std::println("{}: {} posts, {} views", author, posts, views.value_or(0));
}</code></pre>

<p>The select list and the grouping are the same mechanism: a select item is either a mapped
member or an aggregate over one, so <code>select(&amp;Post::author_id, count())</code> is one
list through one code path.</p>

<h2 id="refusal">The query Schemata will not build</h2>

<div class="danger-note">
  <span class="note-title">A bare column beside an aggregate is refused on every engine</span>
  <p>MySQL and MariaDB run with <code>ONLY_FULL_GROUP_BY</code> and reject a column that is
  neither grouped nor aggregated. SQLite accepts the same query and answers it from an
  <em>arbitrary row</em> of the group.</p>
  <p>That is the exact shape of bug this library exists to prevent: code that passes on a
  developer's SQLite and returns different numbers in production. So it is refused when the
  query is built, before any SQL is emitted, on all three engines equally.
  <span class="pill pill-throws">throws</span></p>
</div>

<pre><code data-lang="cpp"><span class="tok-comment">// Refused: title is neither grouped nor aggregated.</span>
db.query&lt;Post&gt;()
  .group_by(&amp;Post::author_id)
  .select(&amp;Post::title, count());          <span class="tok-comment">// query_build_error</span>

<span class="tok-comment">// Fixed either way round:</span>
.select(&amp;Post::author_id, count())                  <span class="tok-comment">// drop it</span>
.select(&amp;Post::author_id, maximum(&amp;Post::title))    <span class="tok-comment">// or aggregate it</span></code></pre>

<p>The rule is checked over the <code>order_by()</code> terms as well, because a perfectly
grouped select list with a bare column in its ordering is the version that actually gets
written. Two related refusals come from the same check:</p>

<ul>
  <li><strong>A grouped query that never calls <code>select()</code></strong> would emit every
      mapped column, and every one of them would break the rule. It is refused with a message
      saying so, which is more useful than naming whichever column comes first.</li>
  <li><strong>A bare column beside an aggregate with no <code>group_by()</code> at all</strong>
      &mdash; there is no one row for it to come from.</li>
</ul>

<h2 id="reading">How results are read back</h2>

<p>The engines do not agree about what an aggregate comes back as, so the type each column is
read with is chosen from the model rather than from the engine:</p>

<div class="table-wrap">
<table>
  <thead><tr><th>Aggregate</th><th>Read as</th><th>Why</th></tr></thead>
  <tbody>
    <tr><td><code>COUNT</code></td><td>int64</td><td>Always a whole number.</td></tr>
    <tr><td><code>SUM</code> of an integer</td><td>int64</td>
        <td>The MySQL family answers with <code>DECIMAL</code>; reading that as a double would
            start losing whole units past 2<sup>53</sup>.</td></tr>
    <tr><td><code>SUM</code> of a decimal</td><td>decimal</td>
        <td>Read as digits and parsed, never fetched as a double.</td></tr>
    <tr><td><code>AVG</code></td><td>real</td>
        <td>Always fractional. Read as a float, since SQLite hands back a real and its text
            rendering would be the only lossy step in the path.</td></tr>
    <tr><td><code>MIN</code>, <code>MAX</code></td><td>the column's own type</td>
        <td>The value stays in the column's domain, so it is read the way the column is.</td></tr>
  </tbody>
</table>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'rows',
  category: 'Data access',
  title: 'Rows by name',
  summary: 'select_rows, for_each_row, count_rows, max_of, aggregate_rows, insert_row, update_rows and delete_rows: reads and writes by table and column name, for a table no entity maps.',
  keywords: ['rows', 'select_rows', 'for_each_row', 'count_rows', 'max_of', 'aggregate_rows',
             'insert_row', 'update_rows', 'delete_rows', 'RowFilter', 'where', 'RowSet',
             'RowView', 'ReadOptions', 'TableTarget', 'RowAggregate', 'RowAggregateKind',
             'OrderBy', 'DeleteLimit', 'add_table', 'runtime', 'by name', 'GROUP BY', 'SUM'],
  body: String.raw`
<h2 id="overview">Tables named as strings</h2>

<p>For a table no entity maps, or a caller that works in rows rather than entities,
<code>&lt;schemata/query/rows.h&gt;</code> reads and writes a table named as a string, its
columns named as strings, its rows narrowed by a <code>RowFilter</code> built from
<code>where::</code>. Every table and column name is quoted by the dialect's identifier
quoting, and an empty one, or one holding a NUL, is refused with
<code>query_build_error</code> before anything is sent. Every value is a bound parameter;
none is spliced into the SQL. Every statement goes through the connection's statement
cache.</p>

<p>Each call has an overload taking a <code>Model</code>. Where the model holds the table
&mdash; an entity's, or one built at runtime with <code>Model::add_table</code> &mdash; a
column it does not map is refused, and values read back as the model types the column.</p>

<h3 id="target">Another schema</h3>

<p>The table is a bare name in the target schema: the connection's default one, or the one
<code>TableTarget::schema</code> (and <code>ReadOptions::schema</code>) names, which
qualifies the table in the statement itself, so no <code>USE</code> is sent. SQLite refuses
a target schema with <code>schema_error</code>.</p>

<h2 id="filters">Filters</h2>

<div class="api">
  <div class="api-sig">RowFilter where::eq(column, value);   where::ne / lt / le / gt / ge
RowFilter where::in(column, std::vector&lt;Value&gt;);
RowFilter where::is_null(column);   RowFilter where::is_not_null(column);
RowFilter where::starts_with(column, prefix);   <span class="tok-comment">// LIKE ? ESCAPE '!'</span>
RowFilter where::all();                          <span class="tok-comment">// every row, said out loud</span>
a &amp;&amp; b,   a || b,   !a</div>
  <div class="api-body">
    <p>An empty filter reads every row. A write refuses an empty filter, so one built up to
    nothing does not reach every row by accident: pass <code>where::all()</code> to mean
    every row.</p>
  </div>
</div>

<h2 id="reads">Reads</h2>

<div class="api">
  <div class="api-sig">RowSet select_rows(Connection&amp;, [const Model&amp;,] table, columns,
                   const RowFilter&amp; = {}, const ReadOptions&amp; = {});
std::int64_t for_each_row(Connection&amp;, [const Model&amp;,] table, columns,
                          const RowFilter&amp;, const ReadOptions&amp;, F&amp;&amp; fn);
std::int64_t count_rows(Connection&amp;, [const Model&amp;,] table,
                        const RowFilter&amp; = {}, const TableTarget&amp; = {});
Value max_of(Connection&amp;, [const Model&amp;,] table, column,
             const RowFilter&amp; = {}, const TableTarget&amp; = {});</div>
  <div class="api-body">
    <p><code>select_rows()</code> returns a <code>RowSet</code>: the columns read and a row
    of values for each. <code>ReadOptions</code> carries <code>order_by</code>,
    <code>limit</code>, <code>offset</code> and the target schema. Without a model the
    column list must be named: <code>SELECT *</code> would read whatever the table has
    today into positions written against yesterday's.</p>
    <p><code>for_each_row()</code> reads the same rows one at a time into a callback taking
    a <code>const RowView&amp;</code>; return <code>false</code> to stop. Text and blob
    views are valid only until the callback returns.</p>
    <p><code>count_rows()</code> is <code>COUNT(*)</code>; <code>max_of()</code> is
    <code>MAX(c)</code>, a null <code>Value</code> where nothing matched.</p>
  </div>
</div>

<h2 id="aggregate-rows">aggregate_rows</h2>

<div class="api">
  <div class="api-sig">enum class RowAggregateKind { sum, count, min, max };

struct RowAggregate {
    RowAggregateKind kind;
    std::string      column;               <span class="tok-comment">// empty: COUNT(*)</span>
    static RowAggregate sum(column);
    static RowAggregate count(column);     <span class="tok-comment">// COUNT(c): rows where c is not NULL</span>
    static RowAggregate count_all();       <span class="tok-comment">// COUNT(*)</span>
    static RowAggregate minimum(column);
    static RowAggregate maximum(column);
};

RowSet aggregate_rows(Connection&amp;, const Model&amp;, std::string_view table,
                      const std::vector&lt;std::string&gt;&amp;  group_columns,
                      const std::vector&lt;RowAggregate&gt;&amp; aggregates,
                      const RowFilter&amp; filter = {}, const TableTarget&amp; target = {});</div>
  <div class="api-body">
    <p>One row per group: <code>SELECT g1, g2, SUM(c) FROM t WHERE &hellip; GROUP BY g1, g2
    ORDER BY g1, g2</code>. Each row's cells are the group columns in order, then the
    aggregates in order; <code>RowSet::columns</code> names an aggregate as
    <code>SUM(c)</code>, <code>COUNT(*)</code> and so on. With no group columns the whole
    filtered set is one group, and where no row matches there is no row at all, not the
    one row of NULLs and zero the engines answer with.</p>
    <p>The factories are <code>minimum</code> and <code>maximum</code> because
    <code>&lt;windows.h&gt;</code> defines <code>min</code> and <code>max</code> as
    macros.</p>
  </div>
</div>

<pre><code data-lang="cpp">schemata::TableTarget world;
world.schema = "hbw_world";

auto per_shop = schemata::aggregate_rows(
    db, model, "sales", {"region", "shop"},
    {schemata::RowAggregate::sum("quantity"), schemata::RowAggregate::count_all()},
    schemata::where::lt("quantity", 50), world);

for (const auto&amp; row : per_shop.rows) {
    auto total = row[2].as_int64();   <span class="tok-comment">// SUM of an integer column: int64</span>
}</code></pre>

<h3 id="aggregate-types">How each cell is typed</h3>

<p>The model must hold the table; it types every cell, by the same rules as the typed
query's <a href="#/aggregates">sum() and group_by()</a>.</p>

<div class="table-wrap">
<table>
<thead><tr><th>Cell</th><th>Read as</th><th>Why</th></tr></thead>
<tbody>
<tr><td>a group column</td><td>the column's own type</td><td>It is the column's value.</td></tr>
<tr><td><code>SUM</code> of an integer</td><td><code>int64</code></td>
    <td>Exact. The MySQL family hands an integer total back as DECIMAL; it is read as an
        integer, not a double that loses whole units past 2<sup>53</sup>.</td></tr>
<tr><td><code>SUM</code> of a DECIMAL</td><td>as the model reads a DECIMAL: a double</td>
    <td>Read through its digits, as a DECIMAL column is. A total wider than a double
        carries (about 15 significant digits) is rounded.</td></tr>
<tr><td><code>SUM</code> of a FLOAT or DOUBLE</td><td>double</td><td>The engines' own sum.</td></tr>
<tr><td><code>MIN</code>, <code>MAX</code></td><td>the column's own type</td>
    <td>The value stays in the column's domain.</td></tr>
<tr><td><code>COUNT(c)</code>, <code>COUNT(*)</code></td><td><code>int64</code></td>
    <td>Never NULL.</td></tr>
</tbody>
</table>
</div>

<p>A <code>SUM</code>, <code>MIN</code> or <code>MAX</code> over only NULLs is a null
<code>Value</code>.</p>

<h3 id="aggregate-refusals">What is refused</h3>

<p>Each of these is a <code>query_build_error</code>, raised before anything is sent: a
model that does not hold the table; a group, aggregate or filter column the model does not
map; a group column named twice; neither group columns nor aggregates; a
<code>SUM</code>, <code>MIN</code> or <code>MAX</code> naming no column; and
<code>SUM</code> of a column that is not an integer, FLOAT, DOUBLE or DECIMAL (a boolean
included). Every cell is a group column or an aggregate, so the shape
<a href="#/aggregates">the typed query refuses</a> &mdash; a column neither grouped nor
aggregated, which <code>ONLY_FULL_GROUP_BY</code> rejects and SQLite answers from an
arbitrary row &mdash; cannot be written here at all.</p>

<h2 id="writes">Writes</h2>

<div class="api">
  <div class="api-sig">std::optional&lt;std::int64_t&gt; insert_row(Connection&amp;, [const Model&amp;,] table,
                                       columns, values, const TableTarget&amp; = {});
std::int64_t update_rows(Connection&amp;, [const Model&amp;,] table, const ColumnValues&amp; set,
                         const RowFilter&amp;, const TableTarget&amp; = {});
std::int64_t delete_rows(Connection&amp;, [const Model&amp;,] table, const RowFilter&amp;,
                         [const DeleteLimit&amp;,] const TableTarget&amp; = {});</div>
  <div class="api-body">
    <p><code>insert_row()</code> returns the generated key where the table has one.
    <code>update_rows()</code> returns the rows matched, a row already holding the values
    included, on every engine. <code>delete_rows()</code> counts its own table's rows, not
    a cascade's; with a <code>DeleteLimit</code> it deletes at most that many, in its
    order, for purging in batches.</p>
  </div>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'raw-sql',
  category: 'Data access',
  title: 'Raw SQL',
  summary: 'from_sql, rows_from_sql and execute_sql: hand-written statements that still come back typed.',
  keywords: ['raw', 'sql', 'from_sql', 'rows_from_sql', 'execute_sql', 'escape hatch',
             'materialise_by_name', 'by name', 'CTE', 'window function', 'UNION',
             'prepare', 'Value', 'parameters'],
  body: String.raw`
<h2 id="why">When the builder is not enough</h2>

<p>The query builder covers filtering, projection, aggregation, grouping, paging and
relationship filters. It does not cover window functions, <code>UNION</code>, recursive CTEs
or an engine's own extensions, and it is not going to &mdash; there is no portable subset of
those worth the surface area.</p>

<p>What matters is that leaving the builder does not mean leaving the type system with it.
Dropping to <code>Connection::prepare()</code> hands back untyped values one column at a
time; these three functions hand back entities and tuples.</p>

<h2 id="entities">from_sql &mdash; entities</h2>

<div class="api">
  <div class="api-sig">template &lt;typename T&gt;
[[nodiscard]] std::vector&lt;T&gt; schemata::from_sql(
    driver::Connection&amp;, const Model&amp;,
    std::string_view sql, const std::vector&lt;Value&gt;&amp; params = {});

<span class="tok-comment">// Or through a Context, which is the one to prefer:</span>
template &lt;typename T&gt;
[[nodiscard]] std::vector&lt;T&gt; Context::from_sql(
    std::string_view sql, const std::vector&lt;Value&gt;&amp; params = {}) const;</div>
  <div class="api-body">
    <p>Runs the statement and materialises every row into <code>T</code>.</p>
    <p>Nothing is tracked: these are plain entities, like everything
    <code>to_vector()</code> returns. Pass one to <code>Context::track()</code> to make it
    writable.</p>
  </div>
</div>

<pre><code data-lang="cpp">auto heavy = db.from_sql&lt;User&gt;(
    "SELECT u.* FROM users u "
    "JOIN orders o ON o.user_id = u.id "
    "GROUP BY u.id HAVING COUNT(*) &gt; ?",
    {schemata::Value{std::int64_t{5}}});</code></pre>

<div class="warn">
  <span class="note-title">Columns are matched by name, not by position</span>
  <p>A hand-written <code>SELECT</code> will not be in the model's declaration order, and
  reading it positionally puts values in the wrong fields wherever the types happen to line
  up &mdash; silently. So <code>from_sql</code> matches on the column name: exactly first,
  then case-insensitively over ASCII, because the engine families disagree about column-name
  case and about nothing else here.</p>
  <p>A mapped column the result does not carry is a <code>query_build_error</code> naming it,
  rather than a null in a column the model says cannot be null. Alias computed columns to the
  column's own name. <span class="pill pill-throws">throws</span></p>
</div>

<div class="note">
  <span class="note-title">Generated SQL still reads positionally</span>
  <p>Both are right for their input. Statements the library emits name every mapped column in
  declaration order, so reading them positionally is fast and a column added out of band
  cannot shift the mapping. That is <code>materialise()</code>; this is
  <code>materialise_by_name()</code>.</p>
</div>

<h2 id="tuples">rows_from_sql &mdash; arbitrary columns</h2>

<div class="api">
  <div class="api-sig">template &lt;typename... Ts&gt;
[[nodiscard]] auto schemata::rows_from_sql(
    driver::Connection&amp;, std::string_view sql,
    const std::vector&lt;Value&gt;&amp; params = {});

template &lt;typename... Ts&gt;
[[nodiscard]] auto Context::rows_from_sql(
    std::string_view sql, const std::vector&lt;Value&gt;&amp; params = {}) const;</div>
  <div class="api-body">
    <p>Positional, not by name: there is no model to match against, and the caller has just
    written the select list. The requested C++ type decides how each column is read, so a
    column asked for as <code>std::string</code> is read as text whatever the engine thinks
    it stored.</p>
    <p>One type comes back as a plain vector rather than a vector of one-element tuples,
    matching <a href="#/queries/projection">select()</a>. Asking for more columns than the
    statement returns throws <code>query_build_error</code>.
    <span class="pill pill-throws">throws</span></p>
    <p>A value the requested type cannot hold &mdash; a <code>DECIMAL</code> total past the
    64-bit range asked for as <code>std::int64_t</code>, or a <code>DOUBLE</code> of 1e300
    asked for the same way &mdash; throws <code>query_error</code> naming the column and what
    the server sent, rather than answering with a number nobody stored.
    <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<pre><code data-lang="cpp">auto totals = db.rows_from_sql&lt;std::string, double&gt;(
    "SELECT region, SUM(amount) FROM sales GROUP BY region");

auto ids = db.rows_from_sql&lt;std::int64_t&gt;("SELECT id FROM posts ORDER BY id");
<span class="tok-comment">// std::vector&lt;std::int64_t&gt;, not std::vector&lt;std::tuple&lt;std::int64_t&gt;&gt;</span></code></pre>

<h2 id="nonquery">execute_sql &mdash; a parameterised write</h2>

<div class="api">
  <div class="api-sig">std::int64_t schemata::execute_sql(
    driver::Connection&amp;, std::string_view sql,
    const std::vector&lt;Value&gt;&amp; params = {});

std::int64_t Context::execute_sql(
    std::string_view sql, const std::vector&lt;Value&gt;&amp; params = {}) const;</div>
  <div class="api-body">
    <p>Runs a statement that returns no rows and reports the engine's affected-row count,
    with the same caveat <code>Query::update()</code> carries: SQLite counts rows matched and
    the MySQL family counts rows changed.</p>
    <p><code>Connection::execute()</code> takes no parameters, so without this the only
    parameterised write available is through an entity &mdash; which means a one-off
    maintenance statement either interpolates its values or does not run here at all.</p>
    <p>The statement is not parsed, so nothing can tell a parameter being stored from one
    being compared, and every parameter is held to the storing rule: a NaN or an infinity is
    refused with <code>query_build_error</code>, as it is on every other write path. A bound of
    infinity belongs in <code>from_sql()</code> or <code>rows_from_sql()</code>, which take it.
    <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<pre><code data-lang="cpp">auto touched = db.execute_sql(
    "UPDATE posts SET title = ? WHERE author_id = ?",
    {schemata::Value{std::string{"Edited"}}, schemata::Value{std::int64_t{1}}});</code></pre>

<h2 id="safety">What is still guaranteed, and what is not</h2>

<p>Parameters are bound, never interpolated, so the values in them are closed the same way
every other value in this library is. What the statement <em>does</em> is yours to get
right: the SQL is not parsed, not rewritten and not checked against the model.</p>

<div class="danger-note">
  <span class="note-title">Raw writes bypass the change tracker</span>
  <p>Exactly as <code>Query::update()</code> and <code>Query::remove()</code> do, and with
  the same consequence: a tracked entity whose row this writes keeps the values it had.</p>
</div>

<div class="tip">
  <span class="note-title">Go through the Context, not through connection()</span>
  <p>Reaching for <code>Context::connection()</code> to run raw SQL is how a statement ends
  up outside the transaction the surrounding code thinks it is in. The forwarders exist so
  that never has to be remembered.</p>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'predicates',
  category: 'Data access',
  title: 'Predicates',
  summary: 'col(), the comparison operators, LIKE, IN and null tests — and the conversions the type system deliberately refuses.',
  keywords: ['predicate', 'col', 'Predicate', 'operator', 'like', 'in', 'not_in', 'is_null',
             'is_not_null', 'Comparand', 'ColumnExpr', 'and', 'or', 'not', 'binding',
             'parameter', 'injection', 'ExprNode', 'BinaryOp', 'UnaryOp', 'emit_expr'],
  body: String.raw`
<h2 id="depth">Typed at the leaf, untyped above it</h2>

<p>The typed layer is exactly <strong>one template deep</strong>.
<code>col(&amp;User::email)</code> is typed, so comparing it against the wrong kind of value
is a compile error. The comparison operators immediately produce an untyped runtime node, and
everything past that point &mdash; <code>&amp;&amp;</code>, <code>||</code>, the emitter, the
query builder &mdash; works on plain runtime values.</p>

<p>The templates never nest, so an expression of any size instantiates nothing beyond its
leaves, and the diagnostics stay short enough to read.</p>

<div class="danger-note">
  <span class="note-title">Values never reach the SQL text</span>
  <p>There is deliberately no literal node in the expression tree. Every comparand becomes a
  bound parameter, which makes sanitisation a property of the design rather than a rule
  somebody has to remember.</p>
</div>

<h2 id="col">col()</h2>

<div class="api">
  <div class="api-sig">template &lt;typename C, typename M&gt;
[[nodiscard]] ColumnExpr&lt;C, M&gt; col(M C::*ptr);</div>
  <div class="api-body">
    <p>Names a mapped member in a predicate. It carries a <code>MemberKey</code> rather than
    a column name &mdash; <code>col()</code> has no model to consult &mdash; and resolution
    to a name happens at emit time. That is also what lets one predicate be emitted against
    more than one dialect.</p>
  </div>
</div>

<h2 id="comparisons">Comparisons</h2>

<div class="api">
  <div class="api-sig">column == value      column == other_column
column != value      column != other_column
column &lt;  value      column &lt;  other_column
column &lt;= value      column &lt;= other_column
column &gt;  value      column &gt;  other_column
column &gt;= value      column &gt;= other_column</div>
  <div class="api-body">
    <p>Each comparison has two overloads &mdash; column against value, and column against
    column &mdash; and both collapse to the same runtime node.</p>
    <p>A column of type <code>std::optional&lt;T&gt;</code> compares against <code>T</code>,
    so a nullable column needs no special spelling.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">using</span> schemata::col;

col(&amp;Order::status) == std::string{<span class="tok-str">"shipped"</span>}
col(&amp;Order::total)  &gt;= <span class="tok-num">100.0</span>
col(&amp;Order::placed_at) &lt; std::chrono::system_clock::now()
col(&amp;Order::shipped_at) &gt; col(&amp;Order::placed_at)</code></pre>

<h2 id="comparand">What will not compile, and why</h2>

<p>The <code>Comparand</code> concept is deliberately <strong>narrower than implicit
conversion</strong>, because the conversions C++ performs silently are exactly the ones that
produce a query nobody meant to write.</p>

<div class="table-wrap">
<table>
<thead><tr><th>Written</th><th>Result</th><th>Because</th></tr></thead>
<tbody>
<tr><td><code>col(&amp;User::active) == 5</code></td><td>compile error</td>
    <td>It would compare a boolean column against <code>true</code>.</td></tr>
<tr><td><code>col(&amp;Post::view_count) == 'x'</code></td><td>compile error</td>
    <td>It would compare against 120.</td></tr>
<tr><td><code>col(&amp;User::active) == some_pointer</code></td><td>compile error</td>
    <td>A pointer converts to <code>bool</code> just as quietly.</td></tr>
<tr><td><code>col(&amp;User::email) == "bob"</code></td><td>fine</td>
    <td>Anything convertible to <code>string_view</code> compares against a text column.</td></tr>
<tr><td><code>col(&amp;Order::total) == 5</code></td><td>fine</td>
    <td>An integer literal against a <code>DOUBLE</code> column is ordinary.</td></tr>
<tr><td><code>col(&amp;Log::at) == system_clock::now()</code></td><td>fine</td>
    <td>A <code>sys_time</code> of <em>any</em> precision compares against a timestamp
        column &mdash; see below.</td></tr>
</tbody>
</table>
</div>

<div class="note">
  <span class="note-title">Why any sys_time precision is accepted</span>
  <p><code>system_clock</code>'s resolution is 100ns on MSVC, 1ns on libstdc++ and
  microseconds on libc++. Requiring an exact match would make identical source compile on one
  platform and fail on the other two. The value is coarsened to microseconds when it is
  bound.</p>
</div>

<h3 id="range">Values the column cannot hold</h3>

<div class="danger-note">
  <span class="note-title">An out-of-range integer throws rather than wrapping</span>
  <p>Conversion between plain numbers is allowed, which admits a value too large for the
  column's own type &mdash; the types alone cannot tell <code>view_count == 5LL</code> from
  <code>view_count == 3000000000LL</code>.</p>
  <p>A <code>static_cast</code> would wrap it silently, and the result is not merely wrong but
  <em>inverted</em>: on an <code>int32</code> column,
  <code>view_count &gt; 3000000000</code> becomes <code>view_count &gt; -1294967296</code>,
  so a filter written to match nothing matches every row. And that reaches
  <code>remove()</code> as readily as <code>to_vector()</code>.</p>
  <p>So building the predicate throws <code>query_build_error</code> instead.</p>
</div>

<div class="warn">
  <span class="note-title">NaN is not a comparand; infinity is</span>
  <p>NaN is unequal to everything, itself included, and the engines do not even agree about
  that: SQLite binds it as NULL, so <code>d != NaN</code> matches no row there and every row on
  the MySQL family. Comparing a column against NaN throws <code>query_build_error</code>;
  compare against the condition the NaN stands for instead &mdash; <code>is_null()</code>, or
  a range.</p>
  <p>Infinity is an ordinary bound: <code>col(&amp;Reading::d) &lt; inf</code> answers the same
  on all three engines. Storing either is another matter. No two engines store them alike, so
  <code>set()</code>, inserts, tracked and bulk updates and <code>execute_sql()</code> refuse
  NaN and both infinities.</p>
</div>

<h2 id="combining">Combining</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] Predicate operator&amp;&amp;(const Predicate&amp;, const Predicate&amp;);
[[nodiscard]] Predicate operator||(const Predicate&amp;, const Predicate&amp;);
[[nodiscard]] Predicate operator!(const Predicate&amp;);</div>
  <div class="api-body">
    <p>Plain non-template operations, so an expression of any size instantiates nothing.</p>
    <p><strong>An empty predicate is the identity</strong>, so a caller building a filter up
    conditionally does not need a special case for "nothing selected yet".</p>
  </div>
</div>

<pre><code data-lang="cpp">schemata::Predicate filter;          <span class="tok-comment">// empty: matches everything</span>

<span class="tok-key">if</span> (opts.active)  { filter = filter &amp;&amp; (col(&amp;User::active) == <span class="tok-key">true</span>); }
<span class="tok-key">if</span> (opts.min_age) { filter = filter &amp;&amp; (col(&amp;User::age) &gt;= *opts.min_age); }

<span class="tok-key">auto</span> rows = db.query&lt;User&gt;().where(filter).to_vector();</code></pre>

<div class="note">
  <span class="note-title">Parentheses are added only where precedence requires them</span>
  <p>Which keeps the emitted SQL readable in a test expectation and in a log.</p>
</div>

<h2 id="like">like()</h2>

<div class="api">
  <div class="api-sig">template &lt;typename C, typename M&gt;
    requires std::same_as&lt;query_operand_t&lt;M&gt;, std::string&gt;
[[nodiscard]] Predicate like(ColumnExpr&lt;C, M&gt; column, std::string_view pattern);</div>
  <div class="api-body">
    <p>The pattern is <strong>bound, not interpolated</strong>, so it carries no injection
    risk whatever it contains.</p>
    <p>Wildcards are yours to write. Schemata does not escape <code>%</code> or
    <code>_</code> in the pattern, because a pattern with no wildcards is a literal match and
    would be better spelled <code>==</code>.</p>
  </div>
</div>

<pre><code data-lang="cpp">like(col(&amp;User::email), <span class="tok-str">"%@example.com"</span>)
like(col(&amp;Article::title), <span class="tok-str">"How to %"</span>)</code></pre>

<div class="warn">
  <span class="note-title">A wildcard in user input is still a wildcard</span>
  <p>Binding the pattern stops injection, not pattern abuse: a search box passed straight
  through lets someone type <code>%</code> and match every row. Escape the user's own
  <code>%</code> and <code>_</code> yourself when the input is not meant to carry
  wildcards.</p>
</div>

<h2 id="in">in() and not_in()</h2>

<div class="api">
  <div class="api-sig">template &lt;typename C, typename M, typename V&gt;
[[nodiscard]] Predicate in(ColumnExpr&lt;C, M&gt;, std::initializer_list&lt;V&gt;);
[[nodiscard]] Predicate in(ColumnExpr&lt;C, M&gt;, const std::vector&lt;V&gt;&amp;);
[[nodiscard]] Predicate not_in(ColumnExpr&lt;C, M&gt;, std::initializer_list&lt;V&gt;);
[[nodiscard]] Predicate not_in(ColumnExpr&lt;C, M&gt;, const std::vector&lt;V&gt;&amp;);</div>
  <div class="api-body">
    <p>Every value is bound individually.</p>
    <p><strong>An empty list is not an error.</strong> It emits a constant &mdash; which is
    what the predicate means &mdash; rather than <code>IN ()</code>, which is a syntax error
    on both engines. Refusing it would push the special case onto every caller filtering by a
    set that happens to be empty.</p>
  </div>
</div>

<pre><code data-lang="cpp">in(col(&amp;Order::status), {<span class="tok-str">"shipped"</span>, <span class="tok-str">"delivered"</span>})
not_in(col(&amp;User::id), banned_ids)          <span class="tok-comment">// a std::vector</span>
in(col(&amp;User::id), std::vector&lt;std::int64_t&gt;{})   <span class="tok-comment">// matches nothing, legally</span></code></pre>

<h2 id="null">Null tests</h2>

<div class="api">
  <div class="api-sig">template &lt;typename C, typename M&gt; Predicate is_null(ColumnExpr&lt;C, M&gt;);
template &lt;typename C, typename M&gt; Predicate is_not_null(ColumnExpr&lt;C, M&gt;);</div>
  <div class="api-body">
    <p>Allowed on <em>any</em> column, not only optional ones: an outer join makes a
    non-nullable column null on the unmatched side.</p>
  </div>
</div>

<pre><code data-lang="cpp">is_null(col(&amp;Order::shipped_at))
is_not_null(col(&amp;User::nickname))</code></pre>

<h2 id="tree">The expression tree</h2>

<p>Usually you never see it. It is public because the emitter is testable without a database,
and because a tool that builds predicates from something other than C++ source has somewhere
to build them.</p>

<div class="api">
  <div class="api-sig">enum class BinaryOp { eq, ne, lt, le, gt, ge, like, and_, or_ };
enum class UnaryOp  { not_, is_null, is_not_null };

struct ColumnRef { MemberKey member; };
struct Literal   { Value value; };                 <span class="tok-comment">// a bound parameter</span>
struct Binary    { BinaryOp op; ExprPtr lhs, rhs; };
struct Unary     { UnaryOp op; ExprPtr operand; };
struct InList    { ExprPtr operand; std::vector&lt;Value&gt; values; bool negated; };

struct ExprNode {
    std::variant&lt;ColumnRef, Literal, Binary, Unary, InList&gt; node;
};

using ExprPtr = std::shared_ptr&lt;const ExprNode&gt;;</div>
  <div class="api-body">
    <p>Shared because predicates are copied freely &mdash; combined, stored on a query, reused
    across runs &mdash; and the nodes are immutable once built.</p>
  </div>
</div>

<div class="api">
  <div class="api-sig">using ColumnResolver = std::function&lt;std::string(const MemberKey&amp;)&gt;;

[[nodiscard]] SqlFragment emit_expr(const ExprNode&amp;      expr,
                                    Dialect              dialect,
                                    const ColumnResolver&amp; resolve);</div>
  <div class="api-body">
    <p>Lowers an expression to SQL. Taking a <em>callback</em> rather than a
    <code>Model</code> keeps the emitter free of the model layer, so every operator,
    precedence rule and quoting decision is testable with a two-line resolver: no database,
    no entity types, no <code>describe()</code>.</p>
  </div>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'tracking',
  category: 'Data access',
  title: 'Change tracking',
  summary: 'How add, track and remove become INSERT, UPDATE and DELETE — minimal updates, foreign-key ordering, and the one gap you fill yourself.',
  keywords: ['ChangeTracker', 'tracking', 'save_changes', 'save_within', 'add', 'track',
             'remove', 'forget', 'clear', 'EntityState', 'snapshot', 'dirty', 'identity',
             'last_insert_id', 'ordering', 'rebaseline', 'minimal update'],
  body: String.raw`
<h2 id="shape">Pointers, not ownership</h2>

<p>The tracker holds pointers to entities <em>you</em> own. It never copies them and never
takes ownership. There is no identity map and no proxying: an entity is a plain struct that
happens to be known to the tracker.</p>

<div class="danger-note">
  <span class="note-title">The one rule</span>
  <p>A tracked entity must outlive the tracker, or be released with <code>forget()</code>.
  Tracking a local that goes out of scope leaves the tracker holding a dangling pointer, and
  the next <code>save_changes()</code> reads through it.</p>
</div>

<p>What the tracker <em>does</em> hold is a <strong>snapshot</strong> of each tracked entity's
column values, taken when it was tracked. That is what makes the UPDATE minimal: at save time
the current values are compared against the snapshot and only the columns that actually
differ are sent.</p>

<h2 id="states">EntityState</h2>

<div class="api">
  <div class="api-sig">enum class schemata::EntityState {
    added,       <span class="tok-comment">// not in the database yet</span>
    unchanged,   <span class="tok-comment">// in the database; UPDATE decided at save time</span>
    removed,     <span class="tok-comment">// in the database, and to be deleted</span>
};</div>
  <div class="api-body">
    <p>There is no <code>modified</code> state, and its absence is the design. Whether a
    tracked entity needs an <code>UPDATE</code> is decided at save time by comparing against
    the snapshot &mdash; not by the caller remembering to say so.</p>
  </div>
</div>

<h2 id="registering">Registering entities</h2>

<div class="api">
  <div class="api-sig">explicit ChangeTracker(const Model&amp; model);
explicit ChangeTracker(const Model&amp;&amp;) = delete;   <span class="tok-comment">// refused at compile time</span>

template &lt;typename T&gt; void add(T&amp; entity);      <span class="tok-comment">// INSERT</span>
template &lt;typename T&gt; void track(T&amp; entity);    <span class="tok-comment">// snapshot; UPDATE what differs</span>
template &lt;typename T&gt; void remove(T&amp; entity);   <span class="tok-comment">// DELETE</span>
template &lt;typename T&gt; void forget(T&amp; entity);   <span class="tok-comment">// stop tracking</span>

std::size_t tracked() const noexcept;
void        clear() noexcept;</div>
  <div class="api-body">
    <p>A tracker outlives the expression that made it, so a temporary model would dangle from
    the first call onwards. That overload is deleted rather than left to surface as a crash
    somewhere else.</p>
    <p><code>track()</code> is what you call after materialising a row you intend to modify.
    Anything changed on it afterwards becomes the <code>UPDATE</code>. Tracking an entity
    again takes a fresh snapshot, so reloading a row into the same object starts from what the
    row holds now &mdash; provided the object still holds the same row.</p>
    <p>An object whose key has changed since it was tracked is refused by
    <code>track()</code> and <code>remove()</code>. An edited key and an object reused for a
    different row look the same from inside the tracker, and each guess deletes or overwrites
    a row nobody asked about. <code>forget()</code> it first if it now stands for another
    row.</p>
    <p><code>forget()</code> discards any pending change to the entity &mdash; the way to
    release one that is about to go out of scope. Work staged for it inside a transaction goes
    with it, so a later rollback neither writes a key back into the object nor puts it back as
    pending. <code>clear()</code> does the same for everything, and also lets go of the keys a
    rollback withdrew, so an id the database later hands out again is not refused as
    stale.</p>
  </div>
</div>

<pre><code data-lang="cpp">User user;
user.email = <span class="tok-str">"ada@example.com"</span>;
db.add(user);
db.save_changes();                <span class="tok-comment">// INSERT; user.id is now the real key</span>

<span class="tok-key">auto</span> found = db.find&lt;User&gt;(user.id);
db.track(*found);                 <span class="tok-comment">// snapshot taken here</span>
found-&gt;email = <span class="tok-str">"ada@lovelace.org"</span>;
db.save_changes();                <span class="tok-comment">// UPDATE users SET email = ? WHERE id = ?</span>

db.remove(*found);
db.save_changes();                <span class="tok-comment">// DELETE</span></code></pre>

<h2 id="saving">save_changes()</h2>

<div class="api">
  <div class="api-sig">std::size_t save_changes(driver::Connection&amp; connection);
std::size_t save_within(driver::Connection&amp; connection);</div>
  <div class="api-body">
    <p>Applies every pending change and returns <strong>the number of statements
    executed</strong>.</p>
    <p><code>save_changes()</code> opens a transaction of its own.
    <code>save_within()</code> does not, and is for a caller who already has one open &mdash;
    which is what <code>Context::save_changes()</code> chooses between for you.</p>
    <p>Throws anything the driver raises. The transaction is rolled back first, so a failed
    save leaves the database as it was. <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<div class="warn">
  <span class="note-title">Why save_within() exists rather than nesting</span>
  <p>Neither engine nests transactions, and they fail differently: SQLite refuses a second
  <code>BEGIN</code>, while MySQL's <code>START TRANSACTION</code> <em>silently commits
  whatever was in flight</em>. A nested save would quietly end the caller's transaction and
  leave half its work committed.</p>
  <p>Each <code>save_within()</code> is atomic inside the caller's transaction: it runs under
  a savepoint of its own, so a failure partway takes back the statements before it and leaves
  every entry pending exactly as it was. A caller who catches the error and carries on does
  not find those rows applied twice. The savepoint is named
  <code>schemata_save_within</code>; do not take one of that name yourself.</p>
  <p>It also refuses a transaction the server has already ended &mdash; a deadlock, a
  trigger's <code>RAISE(ROLLBACK)</code>, DDL's implicit commit &mdash; rather than running
  each statement on its own as if it were still part of one.</p>
</div>

<h2 id="ordering">Ordering follows the foreign keys</h2>

<ul>
  <li><strong>Inserts run parent-first</strong>, so a row never references one that does not
      exist yet.</li>
  <li><strong>Deletes run in reverse</strong>, so a row is never removed while something still
      points at it.</li>
  <li>Within one table, the order entities were registered is preserved.</li>
</ul>

<p>A generated key is read back into the entity after its insert, so the entity holds the
row's real identity when <code>save_changes()</code> returns.</p>

<h2 id="fk-gap">The one gap: a child's foreign key</h2>

<div class="danger-note">
  <span class="note-title">Nothing fills in post.author_id for you</span>
  <p>Navigations are value containers with no link back to the parent object, so nothing in
  the tracker can know that <code>post.author_id</code> was meant to follow
  <code>user.id</code>. Adding both in one call would send whatever <code>author_id</code>
  happened to hold &mdash; a zero &mdash; and the server would reject it.</p>
</div>

<pre><code data-lang="cpp">tracker.add(user);
tracker.save_changes(db);      <span class="tok-comment">// user.id is now the real key</span>

post.author_id = user.id;      <span class="tok-comment">// you assign it</span>
tracker.add(post);
tracker.save_changes(db);</code></pre>

<p><strong>Deletes have no such gap.</strong> The keys already exist, so parents and children
can go in one call and the ordering above handles them.</p>

<h2 id="rebaseline">After a successful save</h2>

<ul>
  <li>Every <code>added</code> and <code>unchanged</code> entity is tracked as
      <code>unchanged</code> with a <strong>fresh snapshot</strong>.</li>
  <li><code>removed</code> entities are forgotten.</li>
</ul>

<p>So calling <code>save_changes()</code> twice does not repeat the work, and an entity you
keep working with stays tracked without re-registering it.</p>

<h2 id="dirty">What counts as changed</h2>

<p>A column is sent when its current <code>Value</code> differs from the snapshot, and
<code>Value</code> equality is by <em>alternative and content</em> &mdash; so a null never
equals a zero, an empty string or an empty blob. Setting an
<code>std::optional</code> field back to <code>std::nullopt</code> is a real change, and
Schemata sends it.</p>

<div class="tip">
  <span class="note-title">If a freshly loaded row saves as dirty, suspect the converter</span>
  <p><code>from_value(to_value(x), y)</code> must give back <code>x</code>. A converter that
  loses a detail on the round trip makes every loaded row look modified. See
  <a href="#/converters">ValueConverter</a>.</p>
</div>

<h2 id="standalone">Using it without a Context</h2>

<pre><code data-lang="cpp"><span class="tok-key">const</span> <span class="tok-key">auto</span> model = build_model();      <span class="tok-comment">// a named local: not a temporary</span>
<span class="tok-key">auto</span> connection = schemata::sqlite(<span class="tok-str">"app.db"</span>);

schemata::ChangeTracker tracker(model);

Order order;
order.reference = <span class="tok-str">"A-1001"</span>;
tracker.add(order);

<span class="tok-key">const</span> <span class="tok-key">auto</span> statements = tracker.save_changes(*connection);
std::println(<span class="tok-str">"{} statement(s)"</span>, statements);</code></pre>
`
});
