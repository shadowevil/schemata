window.SCHEMATA_DOCS = window.SCHEMATA_DOCS || [];

window.SCHEMATA_DOCS.push({
  id: 'overview',
  category: 'Start here',
  title: 'Overview',
  summary: 'What Schemata is, what it deliberately is not, and the four ideas the rest of the library follows from.',
  keywords: ['intro', 'introduction', 'about', 'orm', 'entity framework', 'what is'],
  body: String.raw`
<p><strong>Schemata</strong> is a code-first relational mapping and schema management
library for C++20. The schema lives in your C++ types; the library builds it,
heals it, queries it and reverse-engineers it. It targets exactly three
engines &mdash; <strong>SQLite</strong>, <strong>MySQL</strong> and
<strong>MariaDB</strong> &mdash; and knows each of them properly rather than
pretending they are interchangeable.</p>

<div class="note">
  <span class="note-title">The shape of it</span>
  <p>Describe your entities once. Ask the library to make the database match. Query
  with an expression DSL that will not compile if you compare a column against the
  wrong kind of value. Nothing is generated ahead of time, no macros are required,
  and no code generator runs before your compiler does.</p>
</div>

<h2 id="hello">The whole idea, in one file</h2>

<pre><code data-lang="cpp">#include &lt;schemata/schemata.h&gt;
#include &lt;schemata/sqlite.h&gt;

struct User {
    std::int64_t               id{};
    std::string                email;
    std::optional&lt;std::string&gt; display_name;   // optional means nullable
    bool                       active{true};
    schemata::timestamp        created_at{};
};

template &lt;&gt; struct schemata::Entity&lt;User&gt; {
    static void describe(schemata::EntityBuilder&lt;User&gt;&amp; e) {
        e.table("users");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, email).max_length(255).unique();
        SCH_PROP(e, display_name).max_length(120);
        SCH_PROP(e, active).default_sql("1");
        SCH_PROP(e, created_at);
    }
};

int main() {
    schemata::Model model;
    model.add&lt;User&gt;();

    auto db = schemata::sqlite("app.db");
    schemata::ensure_schema(*db, model);       // creates or heals the table

    using schemata::col;
    auto recent = schemata::from&lt;User&gt;(*db, model)
                      .where(col(&amp;User::active) == true)
                      .order_by(schemata::desc(&amp;User::created_at))
                      .take(20)
                      .to_vector();
}</code></pre>

<h2 id="what-it-is">What it is</h2>

<div class="grid-cards">
  <a class="card" href="#/entities">
    <h4>A code-first model</h4>
    <p>The schema is defined by your C++ structs and one <code>describe()</code> per
    entity. There are no <code>.sql</code> files to keep in step.</p>
  </a>
  <a class="card" href="#/ensure">
    <h4>A self-healing schema</h4>
    <p><code>ensure_schema()</code> compares the model against the live database and
    applies what is missing. Destructive changes are refused unless asked for.</p>
  </a>
  <a class="card" href="#/queries">
    <h4>A typed query DSL</h4>
    <p>Filters, projection, aggregates and grouping, relationship filters, set-based
    writes. <code>col(&amp;User::email) == 5</code> is a compile error, and every
    comparand is a bound parameter.</p>
  </a>
  <a class="card" href="#/tracking">
    <h4>A change tracker</h4>
    <p>Snapshot an entity, modify it, save. Only the columns that actually changed
    are sent.</p>
  </a>
  <a class="card" href="#/migrations">
    <h4>Ordered migrations</h4>
    <p>For the things a differ can never work out: renames, backfills, data moves.
    Run once, in order, recorded with a checksum.</p>
  </a>
  <a class="card" href="#/scaffolding">
    <h4>Scaffolding</h4>
    <p>Point the CLI at a database that already exists and get entity headers back,
    read through the same reader the differ uses.</p>
  </a>
</div>

<h2 id="what-it-is-not">What it deliberately is not</h2>

<ul>
  <li><strong>Not a universal database abstraction.</strong> Three engines, each
      understood in detail. Postgres and Oracle are not on the list, and adding
      them would mean weakening the parts that make this useful.</li>
  <li><strong>Not lazy.</strong> There is no identity map, no proxying and no
      deferred iterator. A navigation nobody asked for costs no statement, and the
      SQL that runs is predictable from reading the call site.</li>
  <li><strong>Not a code generator.</strong> Nothing runs before your compiler.
      The scaffolding tool is a separate, optional program you invoke by hand.</li>
  <li><strong>Not a vendor bundle.</strong> Schemata ships no SQLite amalgamation,
      no <code>libmysqlclient</code>, no Connector/C. You supply the client library
      for the engine you use.</li>
</ul>

<h2 id="decisions">Four decisions that explain the rest</h2>

<h3 id="d-linktime">Backends are chosen at link time</h3>

<p>There is no <code>SCHEMATA_USE_MYSQL</code> preprocessor switch. You include the
header for the engine you want and link the matching archive. Including
<code>&lt;schemata/mysql.h&gt;</code> without linking <code>sch_mysql</code> is a
link error naming the missing factory &mdash; not a silent misconfiguration that
shows up at runtime in production.</p>

<div class="table-wrap">
<table>
<thead><tr><th>Header</th><th>Archive</th><th>Client library you supply</th></tr></thead>
<tbody>
<tr><td><code>&lt;schemata/sqlite.h&gt;</code></td><td><code>sch_sqlite</code></td><td>SQLite amalgamation or system library</td></tr>
<tr><td><code>&lt;schemata/mysql.h&gt;</code></td><td><code>sch_mysql</code></td><td>Oracle MySQL C client</td></tr>
<tr><td><code>&lt;schemata/mariadb.h&gt;</code></td><td><code>sch_mariadb</code></td><td>MariaDB Connector/C</td></tr>
</tbody>
</table>
</div>

<p>All three need <code>sch_core</code>, which contains everything engine-agnostic
and includes no vendor header at all.</p>

<div class="warn">
  <span class="note-title">sch_mysql and sch_mariadb never share a binary</span>
  <p>Both client libraries export the same <code>mysql_*</code> functions, and a linker
  binds each call to whichever library it reads first. A binary linking both archives
  would send one driver's calls into the other's client without a word, so CMake refuses
  a target that links both, and a build outside CMake fails on a duplicate symbol. Nothing
  is lost: the dialect follows the server version, so either archive reaches either
  server. Choose by the client library you are prepared to ship. SQLite links beside
  either.</p>
</div>

<h3 id="d-typed-once">The typed layer is exactly one template deep</h3>

<p><code>col(&amp;User::email)</code> is typed, so comparing it against the wrong kind
of value fails to compile. The comparison operators immediately produce an
untyped runtime node, and everything past that point &mdash; <code>&amp;&amp;</code>,
<code>||</code>, the emitter, the query builder &mdash; works on plain runtime
values. Templates never nest, so diagnostics stay short and compile times stay
flat however large the predicate.</p>

<h3 id="d-navigations">The foreign key is the truth</h3>

<p>A navigation is a plain value container. It stays empty unless a query asks for
it with <code>include()</code>, and nothing about it reaches the schema. That means
a navigation cannot accidentally change your database, and no statement runs that
you did not write.</p>

<h3 id="d-drift">Phantom drift is the enemy</h3>

<p>The failure this library works hardest to avoid is a differ proposing changes to a
database that already matches. Everything is emitted the way it reads back: unique
constraints become unique indexes because that is how both engines report them,
types are compared at whatever granularity the engine can actually represent, and a
property the model does not speak for is never touched.</p>

<div class="tip">
  <span class="note-title">Where to go next</span>
  <p><a href="#/install">Building and linking</a> gets the library into your project.
  <a href="#/quickstart">Quickstart</a> walks a complete program end to end.
  <a href="#/concepts">Core concepts</a> explains the pieces and how they fit.</p>
</div>
`
});

window.SCHEMATA_DOCS.push({
  id: 'install',
  category: 'Start here',
  title: 'Building and linking',
  summary: 'CMake presets, the four archives, and supplying your own engine client library.',
  keywords: ['cmake', 'build', 'link', 'install', 'vendor', 'visual studio', 'ninja', 'preset'],
  body: String.raw`
<h2 id="requirements">Requirements</h2>

<ul>
  <li><strong>C++20.</strong> The floor is set by <code>&lt;format&gt;</code> and the
      <code>&lt;chrono&gt;</code> calendar types: MSVC 19.29, GCC 13, Clang 17.</li>
  <li><strong>CMake 3.23 or newer</strong>, for the header file sets the archives
      install through.</li>
  <li><strong>Visual Studio 2026 for the <code>vs</code> preset</strong>, whose generator is
      <code>Visual Studio 18 2026</code>. An older MSVC that meets the compiler floor
      builds through the Ninja presets instead.</li>
  <li><strong>A client library for each engine you want</strong>, supplied by you.
      Schemata vendors nothing.</li>
  <li><strong>SQLite 3.34, MySQL 8.0 or MariaDB 10.6, or newer.</strong> CI tests each
      of those floors and the current releases, and both servers with
      <code>lower_case_table_names</code> at 0 and at 1. SQLite before 3.35 has no
      <code>DROP COLUMN</code>, so a column leaving the model is dropped there by
      rebuilding its table &mdash; the same change, behind the same
      <code>allow_destructive</code> opt-in.</li>
</ul>

<h2 id="archives">The four archives</h2>

<div class="table-wrap">
<table>
<thead><tr><th>Target</th><th>Contains</th><th>Needs a vendor library</th></tr></thead>
<tbody>
<tr><td><code>sch_core</code></td><td>Model, query DSL, differ, migrator, scaffolder, pool, context</td><td>No</td></tr>
<tr><td><code>sch_sqlite</code></td><td>SQLite driver</td><td>SQLite</td></tr>
<tr><td><code>sch_mysql</code></td><td>MySQL driver</td><td>Oracle MySQL C client</td></tr>
<tr><td><code>sch_mariadb</code></td><td>MariaDB driver (same source as MySQL, different library)</td><td>MariaDB Connector/C</td></tr>
</tbody>
</table>
</div>

<p><code>sch_core</code> never includes a vendor header and never links a vendor
library. The whole schema reader is written in SQL over the abstract
<code>Connection</code> interface, which is why reading
<code>information_schema</code> and reading <code>pragma_table_info</code> live in
the same archive.</p>

<h2 id="configure">Configuring</h2>

<pre><code data-lang="bash">cmake --preset vs             # Visual Studio solution, multi-config
cmake --preset windows-debug  # Ninja, single-config, fast iteration
cmake --build out/build/vs --config Debug</code></pre>

<p>What gets built, and where the vendor code comes from:</p>

<div class="table-wrap">
<table>
<thead><tr><th>Option</th><th>Default</th><th>Effect</th></tr></thead>
<tbody>
<tr><td><code>SCHEMATA_BUILD_SQLITE</code></td><td><code>ON</code></td><td>Build <code>sch_sqlite</code></td></tr>
<tr><td><code>SCHEMATA_BUILD_MYSQL</code></td><td><code>ON</code></td><td>Build <code>sch_mysql</code></td></tr>
<tr><td><code>SCHEMATA_BUILD_MARIADB</code></td><td><code>ON</code></td><td>Build <code>sch_mariadb</code></td></tr>
<tr><td><code>SCHEMATA_BUILD_SCAFFOLD</code></td><td><code>ON</code> standalone, <code>OFF</code> under <code>add_subdirectory</code></td><td>Build the <code>schemata</code> CLI</td></tr>
<tr><td><code>SCHEMATA_BUILD_TESTS</code></td><td><code>ON</code> standalone, <code>OFF</code> under <code>add_subdirectory</code></td><td>Build the test binary</td></tr>
<tr><td><code>SCHEMATA_BUILD_EXAMPLES</code></td><td><code>OFF</code></td><td>Build <code>examples/hbw</code> and its <code>hbw_check</code> program</td></tr>
<tr><td><code>SCHEMATA_WERROR</code></td><td><code>OFF</code></td><td>Treat compiler warnings as errors</td></tr>
<tr><td><code>SCHEMATA_STATIC_RUNTIME</code></td><td><code>OFF</code></td><td>Link the MSVC static runtime (<code>/MT</code>)</td></tr>
<tr><td><code>SCHEMATA_SQLITE_AMALGAMATION</code></td><td>empty</td><td>Directory holding <code>sqlite3.c</code> and <code>sqlite3.h</code>, compiled in place of a system SQLite</td></tr>
<tr><td><code>MySQLClient_ROOT</code></td><td>empty</td><td>Install prefix of the Oracle MySQL client</td></tr>
<tr><td><code>MariaDBClient_ROOT</code></td><td>empty</td><td>Install prefix of MariaDB Connector/C</td></tr>
</tbody>
</table>
</div>

<p>An engine whose client library cannot be found is skipped with a message rather than
failing the configure, so a machine with only SQLite still builds.</p>

<h2 id="consuming">Using it from your project</h2>

<p>Install the package, then ask for it by component. Component names are the target
names in lower case: <code>core</code>, <code>sqlite</code>, <code>mysql</code>,
<code>mariadb</code>.</p>

<pre><code data-lang="bash">cmake --install out/build/vs --config Debug --prefix &lt;prefix&gt;</code></pre>

<pre><code data-lang="cmake">add_executable(app main.cpp)

# SQLite only. Looks for no database client at all.
find_package(Schemata CONFIG REQUIRED COMPONENTS sqlite)
target_link_libraries(app PRIVATE Schemata::core Schemata::sqlite)

# Or MySQL. The package finds the client library you supplied when it was
# built, through the find-module it installs beside itself.
find_package(Schemata CONFIG REQUIRED COMPONENTS mysql)
target_link_libraries(app PRIVATE Schemata::core Schemata::mysql)

# SQLite links beside either server archive. mysql and mariadb do not
# link together -- CMake refuses the target -- and need not: the dialect a
# connection reports is decided by the server it reaches, not by the
# archive, so either one reaches both servers.
find_package(Schemata CONFIG REQUIRED COMPONENTS sqlite mysql)
target_link_libraries(app PRIVATE Schemata::core Schemata::sqlite Schemata::mysql)</code></pre>

<p><strong>Ask for what you link.</strong> A static archive keeps its private dependencies
in its link interface, so <code>Schemata::mysql</code> names the MySQL client and the
package has to find it before the target is usable. <code>find_package(Schemata)</code>
with no components loads every archive the package was built with, and so looks for every
client library among them &mdash; even in a program that only opens a SQLite file.</p>

<p>Consuming the source tree through <code>add_subdirectory</code> works too; link the
<code>sch_core</code>, <code>sch_sqlite</code>, <code>sch_mysql</code> and
<code>sch_mariadb</code> targets directly.</p>

<div class="warn">
  <span class="note-title">Licensing note</span>
  <p>Oracle's <code>libmysqlclient</code> is GPL with a FOSS exception, and MariaDB
  Connector/C is LGPL. Which you link bears directly on how you may distribute a
  binary. This is one reason Schemata does not bundle either.</p>
</div>

<h2 id="vendoring">Supplying SQLite</h2>

<p>SQLite is normally used as the single-file amalgamation. Put
<code>sqlite3.c</code> and <code>sqlite3.h</code> where your build can see them and
point <code>sch_sqlite</code> at them; the repository keeps a <code>vendor/</code>
directory for exactly this and ignores its contents in version control.</p>

<pre><code data-lang="bash"># vendor/ is git-ignored: the amalgamation is yours to fetch, not ours to ship.
mkdir -p vendor/sqlite
# ... place sqlite3.c and sqlite3.h there ...</code></pre>

<h2 id="bigobj">A note for large schemas on MSVC</h2>

<p>A translation unit that instantiates a great many <code>describe()</code> bodies
can exceed the COFF section limit. If you put a hundred entities in one file, add
<code>/bigobj</code>:</p>

<pre><code data-lang="cmake">if (MSVC)
    target_compile_options(app PRIVATE /bigobj)
endif()</code></pre>

<h2 id="testing">Running the tests</h2>

<p>The suite runs against SQLite with no configuration. The MySQL and MariaDB suites
skip themselves unless credentials are in the environment, so a contributor with no
servers still gets a meaningful run.</p>

<pre><code data-lang="bash">export SCHEMATA_TEST_MYSQL_USER=root
export SCHEMATA_TEST_MYSQL_PASSWORD=secret
export SCHEMATA_TEST_MYSQL_HOST=localhost      # default
export SCHEMATA_TEST_MYSQL_PORT=3306           # default

export SCHEMATA_TEST_MARIADB_USER=root
export SCHEMATA_TEST_MARIADB_PASSWORD=secret
export SCHEMATA_TEST_MARIADB_PORT=3307

./out/build/vs/bin/Debug/sch_tests</code></pre>

<p>Each engine suite creates a scratch database, uses it and drops it.</p>
`
});

window.SCHEMATA_DOCS.push({
  id: 'quickstart',
  category: 'Start here',
  title: 'Quickstart',
  summary: 'A complete program: define entities, build the schema, write rows, read them back.',
  keywords: ['tutorial', 'example', 'first', 'getting started', 'walkthrough'],
  body: String.raw`
<p>This builds up one working program. Every step compiles on its own; the finished
version is at the bottom.</p>

<h2 id="step1">1. Describe the entities</h2>

<p>An entity is a plain struct. Nothing is inherited, nothing is registered by a
macro at namespace scope, and the struct has no idea the database exists.</p>

<pre><code data-lang="cpp">#include &lt;schemata/schemata.h&gt;
#include &lt;schemata/sqlite.h&gt;

#include &lt;cstdint&gt;
#include &lt;optional&gt;
#include &lt;string&gt;
#include &lt;vector&gt;

struct User {
    std::int64_t               id{};
    std::string                email;
    std::optional&lt;std::string&gt; display_name;
    bool                       active{true};
    schemata::timestamp        created_at{};

    std::vector&lt;struct Post&gt;   posts;      // navigation, not a column
};

struct Post {
    std::int64_t         id{};
    std::int64_t         author_id{};
    std::string          title;
    std::string          body;
    schemata::timestamp  published_at{};
};</code></pre>

<div class="note">
  <span class="note-title">Value-initialise your members</span>
  <p><code>std::int64_t id;</code> leaves the field indeterminate, and so does
  <code>schemata::timestamp t;</code>. An entity is a plain struct you may declare on
  the stack, so reading one before assigning it has to be safe. Write
  <code>id{}</code>.</p>
</div>

<h2 id="step2">2. Map them</h2>

<p>Specialise <code>schemata::Entity&lt;T&gt;</code> and give it a static
<code>describe()</code>. Column names are passed explicitly because C++20 has no
reflection; <code>SCH_KEY</code> and <code>SCH_PROP</code> remove the duplication
when the column name matches the member name.</p>

<pre><code data-lang="cpp">template &lt;&gt; struct schemata::Entity&lt;User&gt; {
    static void describe(schemata::EntityBuilder&lt;User&gt;&amp; e) {
        e.table("users");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, email).max_length(255).unique();
        SCH_PROP(e, display_name).max_length(120);
        SCH_PROP(e, active).default_sql("1");
        SCH_PROP(e, created_at).default_sql("CURRENT_TIMESTAMP");

        e.has_many("posts", &amp;User::posts, &amp;Post::author_id);
    }
};

template &lt;&gt; struct schemata::Entity&lt;Post&gt; {
    static void describe(schemata::EntityBuilder&lt;Post&gt;&amp; e) {
        e.table("posts");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, author_id);
        SCH_PROP(e, title).max_length(200).indexed();
        SCH_PROP(e, body);
        SCH_PROP(e, published_at);

        e.belongs_to&lt;User&gt;(&amp;Post::author_id)
            .on_delete(schemata::ReferentialAction::cascade);
    }
};</code></pre>

<h2 id="step3">3. Build the model and the schema</h2>

<pre><code data-lang="cpp">schemata::Model model;
model.add&lt;User&gt;().add&lt;Post&gt;();

// Catch mistakes before any DDL runs.
for (const auto&amp; problem : model.validate(schemata::Dialect::sqlite)) {
    std::fprintf(stderr, "model: %s\n", problem.c_str());
}

auto db = schemata::sqlite("app.db");
const auto result = schemata::ensure_schema(*db, model);
std::printf("applied %zu statement(s)\n", result.applied);</code></pre>

<p>Run it twice and the second run applies nothing: the model's fingerprint is
recorded, so an unchanged model costs one query at startup.</p>

<h2 id="step4">4. Write some rows</h2>

<pre><code data-lang="cpp">schemata::ChangeTracker tracker(model);

User bob;
bob.email        = "bob@example.com";
bob.display_name = "Bob";
bob.created_at   = std::chrono::time_point_cast&lt;std::chrono::microseconds&gt;(
                       std::chrono::system_clock::now());

tracker.add(bob);
tracker.save_changes(*db);      // bob.id now holds the generated key

Post hello;
hello.author_id = bob.id;       // the key is real now, so this is safe
hello.title     = "Hello";
hello.body      = "First post.";

tracker.add(hello);
tracker.save_changes(*db);</code></pre>

<div class="warn">
  <span class="note-title">Parents before children</span>
  <p><code>save_changes()</code> orders inserts parent-first, but it cannot fill in a
  child's foreign key for you: a navigation is a value container with no link back to
  the parent object. Save the parent, read its key off the entity, assign it, then
  save the child.</p>
</div>

<h2 id="step5">5. Read them back</h2>

<pre><code data-lang="cpp">using schemata::col;

auto actives = schemata::from&lt;User&gt;(*db, model)
                   .where(col(&amp;User::active) == true)
                   .order_by(schemata::desc(&amp;User::created_at))
                   .include(&amp;User::posts)
                   .take(20)
                   .to_vector();

for (const auto&amp; user : actives) {
    std::printf("%s (%zu post(s))\n", user.email.c_str(), user.posts.size());
}</code></pre>

<p><code>include()</code> runs a second statement rather than a join, so a user is
never repeated once per post and two navigations never multiply against each
other.</p>

<h2 id="step6">6. Update one</h2>

<pre><code data-lang="cpp">auto found = schemata::from&lt;User&gt;(*db, model)
                 .where(col(&amp;User::email) == "bob@example.com")
                 .first();

if (found) {
    User user = *found;
    tracker.track(user);            // snapshot it
    user.display_name = "Robert";   // change it
    tracker.save_changes(*db);      // UPDATE users SET display_name = ? WHERE id = ?
}</code></pre>

<p>Only <code>display_name</code> is sent. The tracker compares the entity against the
snapshot it took at <code>track()</code> and names just the columns that differ.</p>

<h2 id="step7">7. Use a Context instead</h2>

<p>Everything above works standalone. <code>Context</code> is the same thing with the
connection and the model already in hand, plus a tracker and transaction
helpers.</p>

<pre><code data-lang="cpp">schemata::Context ctx(*db, model);
ctx.ensure_schema();

ctx.transaction([&amp;] {
    User user;
    user.email = "carol@example.com";
    ctx.add(user);
    ctx.save_changes();

    Post post;
    post.author_id = user.id;
    post.title     = "Carol's first";
    ctx.add(post);
    ctx.save_changes();
});                                  // commits, or rolls back if it threw

auto carol = ctx.find&lt;User&gt;(1);      // by primary key
auto count = ctx.query&lt;Post&gt;().count();</code></pre>

<h2 id="whole">The whole program</h2>

<pre><code data-lang="cpp">#include &lt;schemata/schemata.h&gt;
#include &lt;schemata/sqlite.h&gt;

#include &lt;chrono&gt;
#include &lt;cstdio&gt;
#include &lt;cstdint&gt;
#include &lt;optional&gt;
#include &lt;string&gt;
#include &lt;vector&gt;

struct Post;

struct User {
    std::int64_t               id{};
    std::string                email;
    std::optional&lt;std::string&gt; display_name;
    bool                       active{true};
    schemata::timestamp        created_at{};
    std::vector&lt;Post&gt;          posts;
};

struct Post {
    std::int64_t        id{};
    std::int64_t        author_id{};
    std::string         title;
    std::string         body;
    schemata::timestamp published_at{};
};

template &lt;&gt; struct schemata::Entity&lt;User&gt; {
    static void describe(schemata::EntityBuilder&lt;User&gt;&amp; e) {
        e.table("users");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, email).max_length(255).unique();
        SCH_PROP(e, display_name).max_length(120);
        SCH_PROP(e, active).default_sql("1");
        SCH_PROP(e, created_at).default_sql("CURRENT_TIMESTAMP");
        e.has_many("posts", &amp;User::posts, &amp;Post::author_id);
    }
};

template &lt;&gt; struct schemata::Entity&lt;Post&gt; {
    static void describe(schemata::EntityBuilder&lt;Post&gt;&amp; e) {
        e.table("posts");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, author_id);
        SCH_PROP(e, title).max_length(200).indexed();
        SCH_PROP(e, body);
        SCH_PROP(e, published_at);
        e.belongs_to&lt;User&gt;(&amp;Post::author_id)
            .on_delete(schemata::ReferentialAction::cascade);
    }
};

int main() {
    schemata::Model model;
    model.add&lt;User&gt;().add&lt;Post&gt;();

    auto db = schemata::sqlite("app.db");
    schemata::Context ctx(*db, model);
    ctx.ensure_schema();

    User bob;
    bob.email      = "bob@example.com";
    bob.created_at = std::chrono::time_point_cast&lt;std::chrono::microseconds&gt;(
                         std::chrono::system_clock::now());
    ctx.add(bob);
    ctx.save_changes();

    Post hello;
    hello.author_id = bob.id;
    hello.title     = "Hello";
    hello.body      = "First post.";
    ctx.add(hello);
    ctx.save_changes();

    using schemata::col;
    for (const auto&amp; user : ctx.query&lt;User&gt;()
                                .where(col(&amp;User::active) == true)
                                .include(&amp;User::posts)
                                .to_vector()) {
        std::printf("%s: %zu post(s)\n", user.email.c_str(), user.posts.size());
    }
}</code></pre>
`
});

window.SCHEMATA_DOCS.push({
  id: 'concepts',
  category: 'Start here',
  title: 'Core concepts',
  summary: 'The pieces of the library, what each is responsible for, and how a request flows through them.',
  keywords: ['architecture', 'design', 'model', 'context', 'differ', 'dialect', 'layers'],
  body: String.raw`
<h2 id="pieces">The pieces</h2>

<div class="table-wrap">
<table>
<thead><tr><th>Piece</th><th>Responsibility</th><th>Header</th></tr></thead>
<tbody>
<tr><td><a href="#/model-api"><code>Model</code></a></td><td>Every mapped entity. The single source of truth for the schema.</td><td><code>model/model.h</code></td></tr>
<tr><td><a href="#/entities"><code>Entity&lt;T&gt;</code></a></td><td>How one struct maps to one table.</td><td><code>model/entity.h</code></td></tr>
<tr><td><a href="#/connecting"><code>Connection</code></a></td><td>One live database session. The only thing the core knows about a backend.</td><td><code>driver/driver.h</code></td></tr>
<tr><td><a href="#/context"><code>Context</code></a></td><td>One unit of work: a connection, a model, and the changes pending on it.</td><td><code>context/context.h</code></td></tr>
<tr><td><a href="#/queries"><code>Query&lt;T&gt;</code></a></td><td>A typed query over one entity.</td><td><code>query/query.h</code></td></tr>
<tr><td><a href="#/tracking"><code>ChangeTracker</code></a></td><td>Pending row changes, applied together.</td><td><code>query/tracker.h</code></td></tr>
<tr><td><a href="#/diff"><code>SchemaDiff</code></a></td><td>What differs between the model and the live database.</td><td><code>schema/differ.h</code></td></tr>
<tr><td><a href="#/snapshot"><code>SchemaSnapshot</code></a></td><td>The live schema, read back.</td><td><code>schema/snapshot.h</code></td></tr>
<tr><td><a href="#/pool"><code>ConnectionPool</code></a></td><td>Connections shared safely between threads.</td><td><code>context/pool.h</code></td></tr>
</tbody>
</table>
</div>

<h2 id="flow-read">How a read flows</h2>

<ol>
  <li><code>col(&amp;User::email) == "bob"</code> builds a typed
      <code>ColumnExpr</code>, compares it, and immediately collapses to an untyped
      <code>Predicate</code>.</li>
  <li><code>Query&lt;T&gt;</code> hands the predicate to <code>QueryPlan</code>, which
      is not a template and so is compiled once for the program.</li>
  <li><code>QueryPlan::select_sql()</code> resolves each <code>MemberKey</code> to a
      quoted column name for the connection's dialect and returns a
      <code>SqlFragment</code>: text plus the parameters to bind, in order.</li>
  <li>The statement is prepared, the parameters bound, and each row read
      <em>positionally</em> in the model's declaration order.</li>
  <li><code>ValueConverter</code> turns each <code>Value</code> back into the C++
      member type.</li>
</ol>

<h2 id="flow-schema">How a schema change flows</h2>

<ol>
  <li><code>ensure_schema()</code> reads the recorded fingerprint from
      <code>__schemata_meta</code>. If it matches the model's, nothing else
      happens.</li>
  <li>Otherwise <code>read_schema()</code> reads the live schema into a
      <code>SchemaSnapshot</code> &mdash; <code>information_schema</code> on the MySQL
      family, <code>pragma_*</code> on SQLite.</li>
  <li><code>diff_schema()</code> compares model against snapshot and produces a
      <code>SchemaDiff</code>: a list of operations, each classified
      <strong>additive</strong>, <strong>widening</strong> or
      <strong>destructive</strong>.</li>
  <li>Destructive operations are refused unless opted into for that call.</li>
  <li>The statements are applied, and the fingerprint recorded only once every one
      of them has succeeded.</li>
</ol>

<h2 id="dialect">Dialect is decided by the server</h2>

<p>A connection reports <code>Dialect::sqlite</code>, <code>Dialect::mysql</code> or
<code>Dialect::mariadb</code> based on what the <em>server</em> says at connect time,
not on which archive you linked. Pointing <code>sch_mysql</code> at a MariaDB server
reports <code>Dialect::mariadb</code>, because the wire protocol is compatible and
the DDL is not.</p>

<pre><code data-lang="cpp">auto db = schemata::mysql(options);
if (db-&gt;dialect() == schemata::Dialect::mariadb) {
    // Pointed at MariaDB despite linking the MySQL client. Fine -- and the
    // DDL Schemata emits will be MariaDB's.
}</code></pre>

<h2 id="comparable">Comparing at the granularity the engine has</h2>

<p>SQLite has five storage classes and type affinity rather than types. A differ that
compared Schemata's full <code>ColumnType</code> vocabulary there would report drift
forever on a database that is in fact correct. Three functions fold both sides to
what the engine can actually distinguish before comparing:</p>

<div class="table-wrap">
<table>
<thead><tr><th>Function</th><th>Folds</th></tr></thead>
<tbody>
<tr><td><code>comparable_type</code></td><td>Every integer width and signedness to <code>int64</code> on SQLite; <code>text</code>, <code>timestamp</code> and <code>date</code> to <code>text</code></td></tr>
<tr><td><code>comparable_action</code></td><td><code>RESTRICT</code> and <code>NO ACTION</code> together on the MySQL family, which implements them identically</td></tr>
<tr><td><code>comparable_collation</code></td><td>Case, everywhere; absent and <code>BINARY</code> together on SQLite</td></tr>
</tbody>
</table>
</div>

<p>Both sides always pass through them. Folding only the value read back would trade
one permanent drift for another.</p>

<h2 id="threading">Threading</h2>

<ul>
  <li>A <code>Connection</code> is <strong>not</strong> thread-safe. That is not
      Schemata's invention: the MySQL C API requires one connection per thread.</li>
  <li>A <code>Context</code> is single-thread-affine, exactly like EF Core's
      <code>DbContext</code>. Change tracking is inherently per-context state.</li>
  <li>A <code>ConnectionPool</code> <strong>is</strong> thread-safe, and a lease gives
      one thread exclusive use of one connection.</li>
  <li>A <code>Model</code> is immutable once built and may be shared freely.</li>
</ul>

<pre><code data-lang="cpp">schemata::ConnectionPool pool([] { return schemata::sqlite("app.db"); });

// Per request, on whatever thread:
schemata::Context ctx(pool.acquire(), model);
auto users = ctx.query&lt;User&gt;().take(50).to_vector();
// The lease goes back to the pool when ctx is destroyed.</code></pre>
`
});
